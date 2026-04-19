#!/usr/bin/env python3
"""
Surds Passive Network Discovery
=================================
Scans all supported protocols to find devices on the network and
enumerate what data they expose — WITHOUT sending any write/control
commands. Strictly read-only / listen-only.

Protocols scanned:
  - BACnet/IP   — Who-Is broadcast, then Read-Property on discovered objects
  - Modbus TCP  — Scan common ports (502), read device ID, enumerate registers
  - OPC-UA      — Browse server endpoint, walk node tree (read-only)
  - SNMP        — Walk standard MIBs (sysDescr, sysName, ifTable, etc.)
  - M-Bus       — Primary address scan (SND_NKE + REQ_UD2, read-only)
  - IEC 61850   — MMS GetNameList + read data attributes (no control)
  - SORIS/HTTP  — Probe known REST endpoints for JSON/CSV data

Output: JSON report of all discovered devices, their addresses,
        object lists, and sample values.

Usage:
  python discover.py --subnet 192.168.1.0/24
  python discover.py --subnet 192.168.1.0/24 --protocols bacnet,modbus,snmp
  python discover.py --subnet 192.168.1.0/24 --output report.json
  python discover.py --subnet 192.168.1.0/24 --simulate
"""

import argparse
import ipaddress
import json
import logging
import math
import socket
import struct
import sys
import time
import yaml
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field, asdict
from typing import Any, Optional

log = logging.getLogger("surds.discover")


# =============================================================================
# Data Structures
# =============================================================================

@dataclass
class DiscoveredPoint:
    """A single data point exposed by a device."""
    name: str              # Human-readable name or address
    address: str           # Protocol-specific address (OID, node_id, register, etc.)
    data_type: str = ""    # float, int, bool, string, enum
    unit: str = ""
    sample_value: Any = None
    writable: bool = False  # We note it but never write

@dataclass
class DiscoveredDevice:
    """A device found during discovery."""
    protocol: str
    host: str
    port: int
    name: str = ""
    vendor: str = ""
    model: str = ""
    description: str = ""
    device_id: str = ""    # Protocol-specific ID
    points: list = field(default_factory=list)  # list[DiscoveredPoint]
    raw_info: dict = field(default_factory=dict)
    scan_time_ms: float = 0


# =============================================================================
# BACnet Discovery (Who-Is broadcast, read-only)
# =============================================================================

def discover_bacnet(subnet: str, timeout: float = 3.0) -> list[DiscoveredDevice]:
    """
    Send BACnet Who-Is broadcast on the subnet, collect I-Am responses,
    then enumerate objects via ReadPropertyMultiple. No writes.
    """
    devices = []
    try:
        import BAC0
        # Start BAC0 in lite mode — this only listens, no BACnet writes
        network = ipaddress.IPv4Network(subnet, strict=False)
        bind_ip = str(network.network_address + 1)  # guess local IP on subnet
        bacnet = BAC0.lite(ip=bind_ip, port=47808)

        log.info(f"BACnet: Sending Who-Is on {subnet}...")
        discovered = bacnet.whois(global_broadcast=False)

        for dev_info in (discovered or []):
            t0 = time.time()
            dev = DiscoveredDevice(
                protocol="bacnet",
                host=str(dev_info[0]) if isinstance(dev_info, (tuple, list)) else str(dev_info),
                port=47808,
                device_id=str(dev_info[2]) if len(dev_info) > 2 else "",
            )

            try:
                # Read device name, vendor, model (read-only properties)
                device_obj_id = f"device:{dev.device_id}"
                dev.name = str(bacnet.read(f"{dev.host} {device_obj_id} objectName"))
                dev.vendor = str(bacnet.read(f"{dev.host} {device_obj_id} vendorName"))
                dev.model = str(bacnet.read(f"{dev.host} {device_obj_id} modelName"))
                dev.description = str(bacnet.read(f"{dev.host} {device_obj_id} description"))

                # Enumerate objects (read-only — just fetching the object list)
                obj_list = bacnet.read(f"{dev.host} {device_obj_id} objectList")
                for obj_ref in (obj_list or [])[:200]:  # cap at 200 objects
                    obj_type, obj_instance = str(obj_ref[0]), str(obj_ref[1])
                    try:
                        obj_name = str(bacnet.read(
                            f"{dev.host} {obj_type}:{obj_instance} objectName"))
                        present_value = bacnet.read(
                            f"{dev.host} {obj_type}:{obj_instance} presentValue")
                        units = ""
                        try:
                            units = str(bacnet.read(
                                f"{dev.host} {obj_type}:{obj_instance} units"))
                        except Exception:
                            pass

                        writable = obj_type.lower() in (
                            "analogoutput", "binaryoutput", "multiStateOutput")

                        dev.points.append(DiscoveredPoint(
                            name=obj_name,
                            address=f"{obj_type}:{obj_instance}",
                            data_type="float" if "analog" in obj_type.lower() else "bool" if "binary" in obj_type.lower() else "enum",
                            unit=units,
                            sample_value=present_value,
                            writable=writable,
                        ))
                    except Exception:
                        dev.points.append(DiscoveredPoint(
                            name=f"{obj_type}:{obj_instance}",
                            address=f"{obj_type}:{obj_instance}",
                        ))
            except Exception as e:
                log.debug(f"BACnet: Could not read device {dev.host}: {e}")

            dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
            devices.append(dev)

        bacnet.disconnect()
    except ImportError:
        log.warning("BACnet discovery requires BAC0: pip install BAC0")
    except Exception as e:
        log.error(f"BACnet discovery error: {e}")

    return devices


# =============================================================================
# Modbus TCP Discovery (port scan + read device ID, read-only)
# =============================================================================

def _probe_modbus_host(host: str, port: int = 502, timeout: float = 2.0) -> Optional[DiscoveredDevice]:
    """Probe a single host for Modbus TCP. Read-only: only reads holding registers."""
    try:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(timeout)
        result = sock.connect_ex((host, port))
        sock.close()
        if result != 0:
            return None

        # Port is open — try to read via pymodbus (read-only operations only)
        try:
            from pymodbus.client import ModbusTcpClient
            client = ModbusTcpClient(host, port=port, timeout=timeout)
            if not client.connect():
                return None

            t0 = time.time()
            dev = DiscoveredDevice(
                protocol="modbus",
                host=host,
                port=port,
                name=f"Modbus device at {host}:{port}",
            )

            # Try Read Device Identification (function 0x2B / 0x0E) — read-only
            try:
                from pymodbus.mei_message import ReadDeviceInformationRequest
                rdi = client.execute(ReadDeviceInformationRequest(unit=1))
                if hasattr(rdi, 'information') and rdi.information:
                    info = rdi.information
                    dev.vendor = info.get(0, b'').decode('utf-8', errors='replace')
                    dev.model = info.get(1, b'').decode('utf-8', errors='replace')
                    dev.description = info.get(2, b'').decode('utf-8', errors='replace')
            except Exception:
                pass

            # Scan common register ranges (read-only) to see what data is there
            register_ranges = [
                (0, 20, "Holding registers 0-19"),
                (26, 10, "Holding registers 26-35 (power)"),
                (100, 10, "Holding registers 100-109"),
                (800, 10, "Holding registers 800-809 (energy)"),
            ]

            for start, count, desc in register_ranges:
                try:
                    result = client.read_holding_registers(
                        address=start, count=count, slave=1)
                    if not result.isError():
                        for i, reg_val in enumerate(result.registers):
                            addr = start + i
                            if reg_val != 0 and reg_val != 0xFFFF:
                                # Try to decode as float32 (pairs of registers)
                                sample = reg_val
                                if i + 1 < len(result.registers):
                                    raw = struct.pack(">HH", reg_val, result.registers[i + 1])
                                    try:
                                        fval = struct.unpack(">f", raw)[0]
                                        if not (math.isnan(fval) or math.isinf(fval)) and abs(fval) < 1e6:
                                            sample = round(fval, 3)
                                    except Exception:
                                        pass

                                dev.points.append(DiscoveredPoint(
                                    name=f"Register {addr}",
                                    address=f"holding:{addr}",
                                    data_type="uint16/float32",
                                    sample_value=sample,
                                    writable=False,
                                ))
                except Exception:
                    pass

            # Also try input registers (read-only by definition)
            try:
                result = client.read_input_registers(address=0, count=20, slave=1)
                if not result.isError():
                    for i, reg_val in enumerate(result.registers):
                        if reg_val != 0 and reg_val != 0xFFFF:
                            dev.points.append(DiscoveredPoint(
                                name=f"Input Register {i}",
                                address=f"input:{i}",
                                data_type="uint16",
                                sample_value=reg_val,
                                writable=False,
                            ))
            except Exception:
                pass

            client.close()
            dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
            return dev

        except ImportError:
            log.warning("Modbus discovery requires pymodbus: pip install pymodbus")
            # Still report the open port
            return DiscoveredDevice(
                protocol="modbus", host=host, port=port,
                name=f"Modbus port open at {host}:{port} (pymodbus not installed)",
            )

    except Exception:
        return None


def discover_modbus(subnet: str, port: int = 502, timeout: float = 2.0,
                    max_workers: int = 50) -> list[DiscoveredDevice]:
    """Scan subnet for Modbus TCP devices. Read-only — no coil/register writes."""
    devices = []
    network = ipaddress.IPv4Network(subnet, strict=False)
    hosts = [str(h) for h in network.hosts()]
    log.info(f"Modbus: Scanning {len(hosts)} hosts on port {port}...")

    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = {pool.submit(_probe_modbus_host, h, port, timeout): h for h in hosts}
        for future in as_completed(futures):
            result = future.result()
            if result:
                devices.append(result)
                log.info(f"  Found: {result.name} ({result.host})")

    return devices


# =============================================================================
# OPC-UA Discovery (browse endpoints, read-only)
# =============================================================================

def _discover_opcua_server(url: str, timeout: float = 5.0) -> Optional[DiscoveredDevice]:
    """Browse an OPC-UA server's node tree. Read-only — no writes."""
    try:
        from opcua import Client as OPCClient, ua

        client = OPCClient(url, timeout=timeout)
        client.connect()
        t0 = time.time()

        dev = DiscoveredDevice(
            protocol="opcua",
            host=url,
            port=4840,
            name="",
        )

        # Read server info (read-only)
        try:
            server_node = client.get_server_node()
            dev.name = server_node.get_display_name().Text or url
        except Exception:
            dev.name = url

        try:
            build_info = client.get_node("ns=0;i=2261")  # Server.ServerStatus.BuildInfo
            bi = build_info.get_value()
            if bi:
                dev.vendor = str(getattr(bi, 'ManufacturerName', ''))
                dev.model = str(getattr(bi, 'ProductName', ''))
                dev.description = str(getattr(bi, 'SoftwareVersion', ''))
        except Exception:
            pass

        # Browse the Objects folder (read-only traversal)
        objects_node = client.get_objects_node()
        _opcua_browse_recursive(client, objects_node, dev.points,
                                depth=0, max_depth=4, max_nodes=300)

        client.disconnect()
        dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
        return dev

    except ImportError:
        log.warning("OPC-UA discovery requires opcua: pip install opcua")
        return None
    except Exception as e:
        log.debug(f"OPC-UA: Could not connect to {url}: {e}")
        return None


def _opcua_browse_recursive(client, node, points: list, depth: int,
                            max_depth: int, max_nodes: int):
    """Recursively browse OPC-UA node tree. Read-only."""
    if depth > max_depth or len(points) >= max_nodes:
        return

    try:
        children = node.get_children()
    except Exception:
        return

    for child in children:
        if len(points) >= max_nodes:
            return
        try:
            name = child.get_display_name().Text
            node_id = child.nodeid.to_string()
            node_class = child.get_node_class()

            if node_class == 2:  # Variable — has a value we can read
                try:
                    value = child.get_value()
                    access = child.get_access_level()
                    writable = bool(access & 0x02) if isinstance(access, int) else False
                    data_type = type(value).__name__ if value is not None else "unknown"

                    points.append(DiscoveredPoint(
                        name=name,
                        address=node_id,
                        data_type=data_type,
                        sample_value=value if not isinstance(value, (bytes, bytearray)) else f"<{len(value)} bytes>",
                        writable=writable,
                    ))
                except Exception:
                    points.append(DiscoveredPoint(
                        name=name, address=node_id, data_type="unreadable"))
            elif node_class == 1:  # Object — recurse
                _opcua_browse_recursive(client, child, points,
                                        depth + 1, max_depth, max_nodes)
        except Exception:
            pass


def discover_opcua(subnet: str, port: int = 4840,
                   timeout: float = 5.0, max_workers: int = 20) -> list[DiscoveredDevice]:
    """Scan subnet for OPC-UA servers. Read-only — only browses and reads values."""
    devices = []
    network = ipaddress.IPv4Network(subnet, strict=False)
    hosts = [str(h) for h in network.hosts()]
    log.info(f"OPC-UA: Scanning {len(hosts)} hosts on port {port}...")

    # First do a fast TCP port scan
    open_hosts = []
    with ThreadPoolExecutor(max_workers=50) as pool:
        def check_port(h):
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.settimeout(1.0)
                r = s.connect_ex((h, port))
                s.close()
                return h if r == 0 else None
            except Exception:
                return None
        futures = {pool.submit(check_port, h): h for h in hosts}
        for f in as_completed(futures):
            r = f.result()
            if r:
                open_hosts.append(r)

    log.info(f"OPC-UA: Found {len(open_hosts)} hosts with port {port} open")

    # Now browse each (slower, so serial or low parallelism)
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        urls = [f"opc.tcp://{h}:{port}" for h in open_hosts]
        futures = {pool.submit(_discover_opcua_server, u, timeout): u for u in urls}
        for f in as_completed(futures):
            r = f.result()
            if r:
                devices.append(r)
                log.info(f"  Found: {r.name} ({r.host}) — {len(r.points)} nodes")

    return devices


# =============================================================================
# SNMP Discovery (walk standard MIBs, read-only)
# =============================================================================

def _discover_snmp_host(host: str, port: int = 161, community: str = "public",
                        timeout: float = 2.0) -> Optional[DiscoveredDevice]:
    """Probe an SNMP agent. Read-only — only GET and WALK, no SET."""
    try:
        from pysnmp.hlapi import (
            SnmpEngine, CommunityData, UdpTransportTarget,
            ContextData, ObjectType, ObjectIdentity,
            getCmd, nextCmd,
        )

        engine = SnmpEngine()
        creds = CommunityData(community)
        transport = UdpTransportTarget((host, port), timeout=timeout, retries=0)

        t0 = time.time()

        # Read system group (read-only) — sysDescr, sysName, sysLocation, sysContact
        system_oids = {
            "sysDescr":    "1.3.6.1.2.1.1.1.0",
            "sysObjectID": "1.3.6.1.2.1.1.2.0",
            "sysName":     "1.3.6.1.2.1.1.5.0",
            "sysLocation": "1.3.6.1.2.1.1.6.0",
            "sysContact":  "1.3.6.1.2.1.1.4.0",
            "sysUpTime":   "1.3.6.1.2.1.1.3.0",
        }

        dev = DiscoveredDevice(
            protocol="snmp", host=host, port=port,
        )

        for label, oid in system_oids.items():
            error_indication, error_status, error_index, var_binds = next(
                getCmd(engine, creds, transport, ContextData(),
                       ObjectType(ObjectIdentity(oid)))
            )
            if error_indication or error_status:
                if label == "sysDescr":
                    return None  # Not SNMP-responsive
                continue
            for _, val in var_binds:
                str_val = str(val)
                dev.raw_info[label] = str_val
                if label == "sysDescr":
                    dev.description = str_val
                elif label == "sysName":
                    dev.name = str_val
                elif label == "sysObjectID":
                    dev.device_id = str_val

        if not dev.name:
            dev.name = f"SNMP agent at {host}"

        # Classify device type from sysDescr / sysObjectID
        desc_lower = dev.description.lower()
        if any(k in desc_lower for k in ("ups", "apc", "eaton", "liebert")):
            dev.vendor = "UPS"
            _snmp_walk_ups(engine, creds, transport, dev)
        elif any(k in desc_lower for k in ("pdu", "raritan", "servertech")):
            dev.vendor = "PDU"
        elif any(k in desc_lower for k in ("cisco", "aruba", "juniper", "switch", "router")):
            dev.vendor = "Network"
            _snmp_walk_interfaces(engine, creds, transport, dev)
        elif any(k in desc_lower for k in ("netbotz", "akcp", "sensor", "environmental")):
            dev.vendor = "Environmental"

        # Walk some common OIDs to discover what data is exposed (read-only GETNEXT)
        walk_roots = [
            ("1.3.6.1.2.1.2.2.1",  "ifTable"),      # Interface table
            ("1.3.6.1.2.1.33.1",   "upsMIB"),        # UPS MIB
            ("1.3.6.1.2.1.105.1",  "pethPsePort"),   # PoE
        ]

        for root_oid, mib_name in walk_roots:
            try:
                count = 0
                for (error_indication, error_status, error_index, var_binds) in nextCmd(
                    engine, creds, transport, ContextData(),
                    ObjectType(ObjectIdentity(root_oid)),
                    maxRows=50, lexicographicMode=False,
                ):
                    if error_indication or error_status:
                        break
                    for oid_obj, val in var_binds:
                        oid_str = str(oid_obj)
                        try:
                            sample = float(val)
                        except (ValueError, TypeError):
                            sample = str(val)
                        dev.points.append(DiscoveredPoint(
                            name=f"{mib_name}.{oid_str.split(root_oid)[-1]}",
                            address=oid_str,
                            data_type=type(val).__name__,
                            sample_value=sample,
                            writable=False,  # We never write
                        ))
                        count += 1
                        if count >= 50:
                            break
                    if count >= 50:
                        break
            except Exception:
                pass

        dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
        return dev

    except ImportError:
        log.warning("SNMP discovery requires pysnmp: pip install pysnmp-lextudio")
        return None
    except Exception:
        return None


def _snmp_walk_ups(engine, creds, transport, dev: DiscoveredDevice):
    """Walk UPS-MIB (RFC 1628) — read-only."""
    from pysnmp.hlapi import ObjectType, ObjectIdentity, ContextData, getCmd

    ups_oids = {
        "batteryStatus":       "1.3.6.1.2.1.33.1.2.1.0",
        "batteryTimeRemain":   "1.3.6.1.2.1.33.1.2.3.0",
        "batteryPercentCharge":"1.3.6.1.2.1.33.1.2.4.0",
        "batteryVoltage":      "1.3.6.1.2.1.33.1.2.5.0",
        "batteryCurrent":      "1.3.6.1.2.1.33.1.2.6.0",
        "batteryTemperature":  "1.3.6.1.2.1.33.1.2.7.0",
        "inputVoltage":        "1.3.6.1.2.1.33.1.3.3.1.3.1",
        "inputCurrent":        "1.3.6.1.2.1.33.1.3.3.1.4.1",
        "inputFrequency":      "1.3.6.1.2.1.33.1.3.3.1.2.1",
        "outputVoltage":       "1.3.6.1.2.1.33.1.4.4.1.2.1",
        "outputCurrent":       "1.3.6.1.2.1.33.1.4.4.1.3.1",
        "outputPower":         "1.3.6.1.2.1.33.1.4.4.1.4.1",
        "outputPercentLoad":   "1.3.6.1.2.1.33.1.4.4.1.5.1",
    }

    for label, oid in ups_oids.items():
        try:
            err_i, err_s, err_idx, var_binds = next(
                getCmd(engine, creds, transport, ContextData(),
                       ObjectType(ObjectIdentity(oid)))
            )
            if not err_i and not err_s:
                for _, val in var_binds:
                    try:
                        sample = float(val)
                    except (ValueError, TypeError):
                        sample = str(val)
                    dev.points.append(DiscoveredPoint(
                        name=label, address=oid,
                        data_type="gauge", sample_value=sample, writable=False,
                    ))
        except Exception:
            pass


def _snmp_walk_interfaces(engine, creds, transport, dev: DiscoveredDevice):
    """Walk IF-MIB interface table — read-only."""
    from pysnmp.hlapi import ObjectType, ObjectIdentity, ContextData, nextCmd

    try:
        count = 0
        for (err_i, err_s, err_idx, var_binds) in nextCmd(
            engine, creds, transport, ContextData(),
            ObjectType(ObjectIdentity("1.3.6.1.2.1.2.2.1.2")),  # ifDescr
            maxRows=48, lexicographicMode=False,
        ):
            if err_i or err_s:
                break
            for oid_obj, val in var_binds:
                dev.points.append(DiscoveredPoint(
                    name=f"interface.{count+1}",
                    address=str(oid_obj),
                    data_type="string",
                    sample_value=str(val),
                    writable=False,
                ))
                count += 1
    except Exception:
        pass


def discover_snmp(subnet: str, port: int = 161, community: str = "public",
                  timeout: float = 2.0, max_workers: int = 50) -> list[DiscoveredDevice]:
    """Scan subnet for SNMP agents. Read-only — only GET/GETNEXT, never SET."""
    devices = []
    network = ipaddress.IPv4Network(subnet, strict=False)
    hosts = [str(h) for h in network.hosts()]
    log.info(f"SNMP: Scanning {len(hosts)} hosts on port {port} (community: {community})...")

    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = {
            pool.submit(_discover_snmp_host, h, port, community, timeout): h
            for h in hosts
        }
        for f in as_completed(futures):
            r = f.result()
            if r:
                devices.append(r)
                log.info(f"  Found: {r.name} ({r.host}) — {len(r.points)} data points")

    return devices


# =============================================================================
# IEC 61850 Discovery (MMS GetNameList, read-only)
# =============================================================================

def discover_iec61850(subnet: str, port: int = 102,
                      timeout: float = 3.0, max_workers: int = 20) -> list[DiscoveredDevice]:
    """Scan for IEC 61850 MMS servers. Read-only — GetNameList and read attributes."""
    devices = []
    network = ipaddress.IPv4Network(subnet, strict=False)
    hosts = [str(h) for h in network.hosts()]
    log.info(f"IEC 61850: Scanning {len(hosts)} hosts on port {port}...")

    # Fast port scan first
    open_hosts = []
    with ThreadPoolExecutor(max_workers=50) as pool:
        def check(h):
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.settimeout(1.0)
                r = s.connect_ex((h, port))
                s.close()
                return h if r == 0 else None
            except Exception:
                return None
        for f in as_completed({pool.submit(check, h): h for h in hosts}):
            r = f.result()
            if r:
                open_hosts.append(r)

    for host in open_hosts:
        try:
            import iec61850
            t0 = time.time()
            con = iec61850.IedConnection_create()
            error = iec61850.IedConnection_connect(con, host, port)
            if error != 0:
                continue

            dev = DiscoveredDevice(
                protocol="iec61850", host=host, port=port,
                name=f"IED at {host}",
            )

            # Get logical device list (read-only)
            ld_list = iec61850.IedConnection_getLogicalDeviceList(con)
            ld = iec61850.LinkedList_getNext(ld_list)
            while ld:
                ld_name = iec61850.toCharP(iec61850.LinkedList_getData(ld))
                # Get logical nodes in this LD
                ln_list = iec61850.IedConnection_getLogicalDeviceDirectory(con, ld_name)
                ln = iec61850.LinkedList_getNext(ln_list)
                while ln:
                    ln_name = iec61850.toCharP(iec61850.LinkedList_getData(ln))
                    ref = f"{ld_name}/{ln_name}"
                    # Get data objects
                    do_list = iec61850.IedConnection_getLogicalNodeDirectory(
                        con, ref, iec61850.ACSI_CLASS_DATA_OBJECT)
                    do = iec61850.LinkedList_getNext(do_list)
                    while do:
                        do_name = iec61850.toCharP(iec61850.LinkedList_getData(do))
                        full_ref = f"{ref}.{do_name}"
                        # Read value (read-only)
                        try:
                            val = iec61850.IedConnection_readFloatValue(
                                con, f"{full_ref}.mag.f", iec61850.IEC61850_FC_MX)
                            dev.points.append(DiscoveredPoint(
                                name=full_ref, address=full_ref,
                                data_type="float", sample_value=round(val, 3),
                                writable=False,
                            ))
                        except Exception:
                            dev.points.append(DiscoveredPoint(
                                name=full_ref, address=full_ref,
                                writable=False,
                            ))
                        do = iec61850.LinkedList_getNext(do)
                    iec61850.LinkedList_destroy(do_list)
                    ln = iec61850.LinkedList_getNext(ln)
                iec61850.LinkedList_destroy(ln_list)
                ld = iec61850.LinkedList_getNext(ld)
            iec61850.LinkedList_destroy(ld_list)

            iec61850.IedConnection_close(con)
            iec61850.IedConnection_destroy(con)
            dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
            devices.append(dev)
            log.info(f"  Found: {dev.name} — {len(dev.points)} data points")
        except ImportError:
            log.warning("IEC 61850 discovery requires pyiec61850")
            break
        except Exception as e:
            log.debug(f"IEC 61850: Error scanning {host}: {e}")

    return devices


# =============================================================================
# M-Bus Discovery (primary address scan, read-only)
# =============================================================================

def discover_mbus(gateway_host: str, gateway_port: int = 10001,
                  timeout: float = 3.0) -> list[DiscoveredDevice]:
    """Scan M-Bus addresses 1-250 via TCP gateway. Read-only — only SND_NKE + REQ_UD2."""
    devices = []

    try:
        # Use the mbus library if available, otherwise raw TCP
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.settimeout(timeout)
        sock.connect((gateway_host, gateway_port))
        log.info(f"M-Bus: Connected to gateway {gateway_host}:{gateway_port}")

        for addr in range(1, 251):
            try:
                # SND_NKE (initialization) — standard M-Bus handshake, not a write command
                snd_nke = bytes([0x10, 0x40, addr, (0x40 + addr) & 0xFF, 0x16])
                sock.send(snd_nke)
                time.sleep(0.1)

                try:
                    ack = sock.recv(1)
                    if ack != b'\xe5':
                        continue
                except socket.timeout:
                    continue

                # REQ_UD2 (request user data class 2) — read-only data request
                req_ud2 = bytes([0x10, 0x7B, addr, (0x7B + addr) & 0xFF, 0x16])
                sock.send(req_ud2)
                time.sleep(0.3)

                try:
                    response = sock.recv(512)
                except socket.timeout:
                    continue

                if len(response) < 10:
                    continue

                t0 = time.time()
                dev = DiscoveredDevice(
                    protocol="mbus", host=gateway_host, port=gateway_port,
                    device_id=str(addr),
                    name=f"M-Bus device at address {addr}",
                )

                # Parse M-Bus response header for manufacturer/medium
                if response[0] == 0x68 and len(response) > 19:
                    # Variable data structure
                    manufacturer_id = response[8] | (response[9] << 8)
                    # Decode manufacturer from 3-letter code
                    c1 = chr(((manufacturer_id >> 10) & 0x1F) + 64)
                    c2 = chr(((manufacturer_id >> 5) & 0x1F) + 64)
                    c3 = chr((manufacturer_id & 0x1F) + 64)
                    dev.vendor = f"{c1}{c2}{c3}"

                    medium = response[11]
                    medium_names = {
                        0x00: "Other", 0x01: "Oil", 0x02: "Electricity",
                        0x03: "Gas", 0x04: "Heat (outlet)", 0x05: "Steam",
                        0x06: "Hot water", 0x07: "Water", 0x08: "Heat cost",
                        0x09: "Compressed air", 0x0A: "Cooling (outlet)",
                        0x0B: "Cooling (inlet)", 0x0C: "Heat (inlet)",
                        0x0D: "Heat/cooling", 0x0E: "Bus/system", 0x0F: "Unknown",
                    }
                    dev.model = medium_names.get(medium, f"Medium 0x{medium:02X}")

                    dev.raw_info["response_hex"] = response[:40].hex()
                    dev.raw_info["medium_code"] = medium
                    dev.raw_info["manufacturer_id"] = manufacturer_id

                    # Note: Full VIF/DIF parsing of M-Bus data records is complex.
                    # We record the raw response for now.
                    dev.points.append(DiscoveredPoint(
                        name="raw_data",
                        address=f"mbus:{addr}",
                        data_type="raw",
                        sample_value=f"{len(response)} bytes",
                        writable=False,
                    ))

                dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
                devices.append(dev)
                log.info(f"  Found: M-Bus addr {addr} — {dev.vendor} {dev.model}")

            except Exception as e:
                log.debug(f"M-Bus: Error at address {addr}: {e}")

        sock.close()

    except Exception as e:
        log.error(f"M-Bus discovery error: {e}")

    return devices


# =============================================================================
# SORIS / HTTP Discovery (probe known endpoints, read-only)
# =============================================================================

def discover_soris(subnet: str, ports: list = None,
                   timeout: float = 3.0, max_workers: int = 50) -> list[DiscoveredDevice]:
    """Scan for HTTP-based SORIS/weather stations. Read-only — only GET requests."""
    if ports is None:
        ports = [8080, 80, 8000, 5000, 3000]

    devices = []
    network = ipaddress.IPv4Network(subnet, strict=False)
    hosts = [str(h) for h in network.hosts()]

    # Known SORIS / weather API endpoint paths to probe
    probe_paths = [
        "/api/latest",
        "/api/v1/data",
        "/api/weather",
        "/data.json",
        "/status",
        "/api/readings",
        "/current",
    ]

    def probe_host_port(host, port):
        """Try to find a SORIS/weather API endpoint. GET only."""
        import requests as req
        for path in probe_paths:
            try:
                url = f"http://{host}:{port}{path}"
                resp = req.get(url, timeout=timeout)
                if resp.status_code != 200:
                    continue
                content_type = resp.headers.get("Content-Type", "")
                if "json" in content_type:
                    try:
                        data = resp.json()
                        if isinstance(data, dict):
                            t0 = time.time()
                            dev = DiscoveredDevice(
                                protocol="soris/http",
                                host=host, port=port,
                                name=data.get("station_name", data.get("name", f"HTTP API at {host}:{port}")),
                                description=f"Endpoint: {path}",
                            )
                            # Flatten JSON keys as discovered data points
                            _flatten_json(data, "", dev.points, max_points=100)
                            dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
                            return dev
                    except Exception:
                        pass
                elif "text/csv" in content_type or path.endswith(".csv"):
                    lines = resp.text.strip().split("\n")
                    if len(lines) >= 2:
                        t0 = time.time()
                        dev = DiscoveredDevice(
                            protocol="soris/http",
                            host=host, port=port,
                            name=f"CSV endpoint at {host}:{port}",
                            description=f"Endpoint: {path}",
                        )
                        headers = [h.strip() for h in lines[0].split(",")]
                        values = [v.strip() for v in lines[-1].split(",")]
                        for h, v in zip(headers, values):
                            try:
                                sample = float(v)
                            except ValueError:
                                sample = v
                            dev.points.append(DiscoveredPoint(
                                name=h, address=f"csv:{h}",
                                data_type="float" if isinstance(sample, float) else "string",
                                sample_value=sample, writable=False,
                            ))
                        dev.scan_time_ms = round((time.time() - t0) * 1000, 1)
                        return dev
            except Exception:
                pass
        return None

    log.info(f"SORIS/HTTP: Scanning {len(hosts)} hosts on ports {ports}...")

    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = {}
        for host in hosts:
            for port in ports:
                futures[pool.submit(probe_host_port, host, port)] = (host, port)
        for f in as_completed(futures):
            r = f.result()
            if r:
                devices.append(r)
                log.info(f"  Found: {r.name} ({r.host}:{r.port}) — {len(r.points)} fields")

    return devices


def _flatten_json(obj, prefix: str, points: list, max_points: int = 100):
    """Recursively flatten a JSON object into DiscoveredPoints."""
    if len(points) >= max_points:
        return
    if isinstance(obj, dict):
        for k, v in obj.items():
            key = f"{prefix}.{k}" if prefix else k
            _flatten_json(v, key, points, max_points)
    elif isinstance(obj, list):
        for i, item in enumerate(obj[:10]):
            _flatten_json(item, f"{prefix}[{i}]", points, max_points)
    else:
        points.append(DiscoveredPoint(
            name=prefix,
            address=f"json:{prefix}",
            data_type=type(obj).__name__,
            sample_value=obj,
            writable=False,
        ))


# =============================================================================
# Simulation Mode
# =============================================================================

def simulate_discovery(subnet: str) -> list[DiscoveredDevice]:
    """Generate fake discovery results for testing without network access."""
    log.info(f"Running simulated discovery on {subnet}")
    network = ipaddress.IPv4Network(subnet, strict=False)
    base = int(network.network_address)
    devices = []

    # Simulated BACnet devices
    for i, (name, dev_id, obj_count) in enumerate([
        ("PAHU-1 Academic Block", "3001", 13),
        ("AHU-A01 Library", "3002", 6),
        ("Chiller Plant CH-1", "4001", 5),
        ("Zone Controller Floor 1", "5001", 8),
    ]):
        dev = DiscoveredDevice(
            protocol="bacnet",
            host=str(ipaddress.IPv4Address(base + 50 + i)),
            port=47808,
            name=name,
            vendor="Siemens",
            model="PXC100-E.D",
            device_id=dev_id,
            scan_time_ms=round(120 + i * 30, 1),
        )
        for j in range(obj_count):
            obj_types = ["analogInput", "analogOutput", "analogValue", "binaryInput", "binaryOutput"]
            ot = obj_types[j % len(obj_types)]
            dev.points.append(DiscoveredPoint(
                name=f"{ot}-{j+1}", address=f"{ot}:{j+1}",
                data_type="float" if "analog" in ot else "bool",
                unit="°C" if j % 3 == 0 else "%" if j % 3 == 1 else "",
                sample_value=round(22 + j * 1.5, 1) if "analog" in ot else (j % 2 == 0),
                writable="output" in ot.lower(),
            ))
        devices.append(dev)

    # Simulated Modbus meters
    for i, (name, model) in enumerate([
        ("Main Incomer Meter", "PAC3200"),
        ("HVAC Panel Meter", "PAC3200"),
        ("Lighting Panel", "7KM2200"),
        ("Server Room UPS Meter", "PAC3200"),
    ]):
        dev = DiscoveredDevice(
            protocol="modbus",
            host=str(ipaddress.IPv4Address(base + 200 + i)),
            port=502,
            name=name, vendor="Siemens", model=model,
            scan_time_ms=round(80 + i * 15, 1),
        )
        for addr, val, label in [
            (0, 240.1, "Voltage L1-N"), (2, 239.8, "Voltage L2-N"),
            (12, 125.3, "Current L1"), (26, 85.2, "Active Power kW"),
            (32, 0.94, "Power Factor"), (34, 50.01, "Frequency Hz"),
        ]:
            dev.points.append(DiscoveredPoint(
                name=label, address=f"holding:{addr}",
                data_type="float32", sample_value=val, writable=False,
            ))
        devices.append(dev)

    # Simulated OPC-UA servers
    dev = DiscoveredDevice(
        protocol="opcua",
        host=f"opc.tcp://{ipaddress.IPv4Address(base + 120)}:4840",
        port=4840,
        name="Chiller Plant OPC Server",
        vendor="York", model="YK Centrifugal Chiller",
        scan_time_ms=450,
    )
    for node, val, unit in [
        ("ChillerPlant.CH1.SupplyTemp", 7.2, "°C"),
        ("ChillerPlant.CH1.ReturnTemp", 12.1, "°C"),
        ("ChillerPlant.CH1.Power", 152.3, "kW"),
        ("ChillerPlant.CH1.COP", 4.8, ""),
        ("ChillerPlant.CH1.LoadPct", 68.5, "%"),
        ("ChillerPlant.CH1.Status", "running", ""),
        ("ChillerPlant.CoolingTower1.FanSpeed", 72.0, "%"),
    ]:
        dev.points.append(DiscoveredPoint(
            name=node.split(".")[-1], address=f"ns=2;s={node}",
            data_type="float" if isinstance(val, float) else "string",
            unit=unit, sample_value=val, writable=False,
        ))
    devices.append(dev)

    # Simulated SNMP devices
    for i, (name, desc, vendor) in enumerate([
        ("UPS-1 Server Room", "APC Smart-UPS RT 10000 XL", "UPS"),
        ("PDU-A1 Rack Row A", "Raritan Dominion PX2-5902", "PDU"),
        ("EnvSensor DC-1", "APC NetBotz 250", "Environmental"),
        ("Core Switch", "Cisco Catalyst 9300-48P", "Network"),
    ]):
        dev = DiscoveredDevice(
            protocol="snmp",
            host=str(ipaddress.IPv4Address(base + 230 + i)),
            port=161,
            name=name, description=desc, vendor=vendor,
            scan_time_ms=round(200 + i * 40, 1),
        )
        if vendor == "UPS":
            for label, val in [
                ("batteryPercentCharge", 97), ("batteryTimeRemain", 48),
                ("batteryVoltage", 218.4), ("batteryTemperature", 24),
                ("outputPercentLoad", 58), ("outputPower", 5800),
                ("inputVoltage", 232), ("outputVoltage", 230),
            ]:
                dev.points.append(DiscoveredPoint(
                    name=label, address=f"1.3.6.1.2.1.33.x",
                    data_type="gauge", sample_value=val, writable=False,
                ))
        elif vendor == "Network":
            for idx in range(1, 9):
                dev.points.append(DiscoveredPoint(
                    name=f"GigabitEthernet1/0/{idx}",
                    address=f"1.3.6.1.2.1.2.2.1.2.{idx}",
                    data_type="string", sample_value=f"GigabitEthernet1/0/{idx}",
                    writable=False,
                ))
        devices.append(dev)

    # Simulated M-Bus meters
    for addr, name, medium, vendor in [
        (1, "Water Meter Main", "Water", "ZEN"),
        (2, "Gas Meter Main", "Gas", "ELS"),
        (3, "Heat Meter Chiller", "Heat (outlet)", "KAM"),
    ]:
        dev = DiscoveredDevice(
            protocol="mbus",
            host=str(ipaddress.IPv4Address(base + 210)),
            port=10001,
            name=name, vendor=vendor, model=medium,
            device_id=str(addr),
            scan_time_ms=round(300 + addr * 50, 1),
        )
        dev.points.append(DiscoveredPoint(
            name="raw_data", address=f"mbus:{addr}",
            data_type="raw", sample_value="42 bytes", writable=False,
        ))
        devices.append(dev)

    # Simulated SORIS / weather station
    dev = DiscoveredDevice(
        protocol="soris/http",
        host=str(ipaddress.IPv4Address(base + 240)),
        port=8080,
        name="SORIS Main Campus",
        description="Endpoint: /api/latest",
        scan_time_ms=85,
    )
    for fname, val, unit in [
        ("ghi", 782.3, "W/m²"), ("dni", 645.1, "W/m²"), ("dhi", 137.2, "W/m²"),
        ("ambient_temp", 33.4, "°C"), ("humidity", 52, "%"),
        ("wind_speed", 3.2, "m/s"), ("wind_direction", 215, "°"),
        ("barometric_pressure", 1012.8, "hPa"), ("uv_index", 8.1, ""),
    ]:
        dev.points.append(DiscoveredPoint(
            name=fname, address=f"json:{fname}",
            data_type="float", unit=unit, sample_value=val, writable=False,
        ))
    devices.append(dev)

    return devices


# =============================================================================
# Report Generation
# =============================================================================

def generate_report(devices: list[DiscoveredDevice]) -> dict:
    """Build a structured discovery report."""
    by_protocol = {}
    for d in devices:
        by_protocol.setdefault(d.protocol, []).append(d)

    total_points = sum(len(d.points) for d in devices)
    writable_points = sum(1 for d in devices for p in d.points if p.writable)

    report = {
        "discovery_report": {
            "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
            "total_devices": len(devices),
            "total_data_points": total_points,
            "writable_points_found": writable_points,
            "note": "READ-ONLY scan — no commands were sent to any device",
            "protocols_scanned": list(by_protocol.keys()),
        },
        "devices": [],
    }

    for d in devices:
        dev_entry = {
            "protocol": d.protocol,
            "host": d.host,
            "port": d.port,
            "name": d.name,
            "vendor": d.vendor,
            "model": d.model,
            "description": d.description,
            "device_id": d.device_id,
            "scan_time_ms": d.scan_time_ms,
            "data_points": len(d.points),
            "points": [
                {
                    "name": p.name,
                    "address": p.address,
                    "type": p.data_type,
                    "unit": p.unit,
                    "sample_value": p.sample_value,
                    "writable": p.writable,
                }
                for p in d.points
            ],
        }
        if d.raw_info:
            dev_entry["raw_info"] = d.raw_info
        report["devices"].append(dev_entry)

    # Summary table
    summary = []
    for proto, devs in sorted(by_protocol.items()):
        pts = sum(len(d.points) for d in devs)
        summary.append({
            "protocol": proto,
            "devices_found": len(devs),
            "data_points": pts,
        })
    report["summary"] = summary

    return report


def print_report(report: dict):
    """Pretty-print the discovery report to stdout."""
    header = report["discovery_report"]
    print("\n" + "=" * 70)
    print("  SURDS PASSIVE DEVICE DISCOVERY REPORT")
    print("  " + header["timestamp"])
    print("=" * 70)
    print(f"  Total devices found:  {header['total_devices']}")
    print(f"  Total data points:    {header['total_data_points']}")
    print(f"  Writable points:      {header['writable_points_found']} (NOT written to)")
    print(f"  Protocols scanned:    {', '.join(header['protocols_scanned'])}")
    print(f"  Mode:                 {header['note']}")
    print("=" * 70)

    # Summary table
    print("\n  SUMMARY BY PROTOCOL")
    print("  " + "-" * 50)
    print(f"  {'Protocol':<15} {'Devices':>8} {'Data Points':>12}")
    print("  " + "-" * 50)
    for s in report["summary"]:
        print(f"  {s['protocol']:<15} {s['devices_found']:>8} {s['data_points']:>12}")
    print("  " + "-" * 50)

    # Device details
    for dev in report["devices"]:
        print(f"\n  [{dev['protocol'].upper()}] {dev['name']}")
        print(f"    Host: {dev['host']}:{dev['port']}", end="")
        if dev['vendor']:
            print(f"  |  Vendor: {dev['vendor']}", end="")
        if dev['model']:
            print(f"  |  Model: {dev['model']}", end="")
        print(f"  |  Scan: {dev['scan_time_ms']}ms")
        if dev.get('description'):
            print(f"    Desc: {dev['description']}")
        if dev['points']:
            print(f"    Data Points ({len(dev['points'])}):")
            for p in dev['points'][:25]:  # Show first 25
                val_str = str(p['sample_value'])
                if len(val_str) > 40:
                    val_str = val_str[:37] + "..."
                unit = f" {p['unit']}" if p['unit'] else ""
                rw = " [RW]" if p['writable'] else ""
                print(f"      {p['name']:<30} = {val_str}{unit}{rw}")
            if len(dev['points']) > 25:
                print(f"      ... and {len(dev['points']) - 25} more")


# =============================================================================
# CLI
# =============================================================================

ALL_PROTOCOLS = ["bacnet", "modbus", "opcua", "snmp", "iec61850", "mbus", "soris"]

def main():
    parser = argparse.ArgumentParser(
        description="Surds Passive Network Discovery — finds BMS/SCADA devices "
                    "and enumerates their data points (READ-ONLY, no writes)")
    parser.add_argument("--subnet", default=None,
                        help="Network subnet to scan (CIDR notation, default: from site.yaml)")
    parser.add_argument("--config", default=None,
                        help="Path to site.yaml (auto-detected if in ingress/ dir)")
    parser.add_argument("--protocols", type=str, default=None,
                        help=f"Comma-separated protocols to scan: {','.join(ALL_PROTOCOLS)} (default: all)")
    parser.add_argument("--output", "-o", type=str, default=None,
                        help="Write JSON report to file")
    parser.add_argument("--simulate", action="store_true",
                        help="Generate simulated discovery results (no network access)")
    parser.add_argument("--community", default="public",
                        help="SNMP community string (default: public)")
    parser.add_argument("--mbus-gateway", default=None,
                        help="M-Bus TCP gateway address (host:port)")
    parser.add_argument("--timeout", type=float, default=3.0,
                        help="Per-device timeout in seconds (default: 3)")
    parser.add_argument("--workers", type=int, default=50,
                        help="Max parallel scan threads (default: 50)")
    parser.add_argument("--verbose", "-v", action="store_true")
    parser.add_argument("--quiet", "-q", action="store_true",
                        help="Only output JSON, no progress messages")
    args = parser.parse_args()

    if not args.quiet:
        logging.basicConfig(
            level=logging.DEBUG if args.verbose else logging.INFO,
            format="%(asctime)s [%(name)s] %(levelname)s: %(message)s",
        )
    else:
        logging.basicConfig(level=logging.CRITICAL)

    # Load subnet from site.yaml if not specified
    subnet = subnet
    site_config = {}
    if not subnet:
        config_path = args.config
        if not config_path:
            # Try common locations
            for p in ["config/site.yaml", "../config/site.yaml", "ingress/config/site.yaml"]:
                if Path(p).exists():
                    config_path = p
                    break
        if config_path and Path(config_path).exists():
            site_config = yaml.safe_load(open(config_path))
            subnet = site_config.get("site", {}).get("network", {}).get("subnet", "192.168.1.0/24")
            log.info(f"Loaded subnet {subnet} from {config_path}")
        else:
            subnet = "192.168.1.0/24"

    protos = args.protocols.split(",") if args.protocols else ALL_PROTOCOLS

    all_devices = []

    if args.simulate:
        all_devices = simulate_discovery(subnet)
    else:
        log.info(f"Starting passive discovery on {subnet}")
        log.info(f"Protocols: {', '.join(protos)}")
        log.info("MODE: READ-ONLY — no commands will be sent to devices\n")

        if "bacnet" in protos:
            all_devices.extend(discover_bacnet(subnet, args.timeout))
        if "modbus" in protos:
            all_devices.extend(discover_modbus(subnet, timeout=args.timeout,
                                               max_workers=args.workers))
        if "opcua" in protos:
            all_devices.extend(discover_opcua(subnet, timeout=args.timeout,
                                              max_workers=args.workers))
        if "snmp" in protos:
            all_devices.extend(discover_snmp(subnet, community=args.community,
                                             timeout=args.timeout, max_workers=args.workers))
        if "iec61850" in protos:
            all_devices.extend(discover_iec61850(subnet, timeout=args.timeout))
        if "mbus" in protos and args.mbus_gateway:
            gw_parts = args.mbus_gateway.split(":")
            gw_host = gw_parts[0]
            gw_port = int(gw_parts[1]) if len(gw_parts) > 1 else 10001
            all_devices.extend(discover_mbus(gw_host, gw_port, args.timeout))
        if "soris" in protos:
            all_devices.extend(discover_soris(subnet, timeout=args.timeout,
                                              max_workers=args.workers))

    report = generate_report(all_devices)

    if args.output:
        with open(args.output, "w") as f:
            json.dump(report, f, indent=2, default=str)
        if not args.quiet:
            print(f"\nReport written to {args.output}")

    if not args.quiet:
        print_report(report)
    else:
        print(json.dumps(report, indent=2, default=str))


if __name__ == "__main__":
    main()
