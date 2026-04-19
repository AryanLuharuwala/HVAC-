"""
Surds SNMP Ingress Driver
===========================
Reads data from network-managed devices via SNMP (v2c/v3).

Dependencies: pysnmp (pip install pysnmp-lextudio)

SNMP is used in BMS/datacenter environments for:
  - UPS systems (APC, Eaton, Liebert) — battery status, load, runtime
  - PDUs (Raritan, ServerTech, APC) — per-outlet power, current
  - Network switches (Cisco, Aruba) — PoE power, port status
  - Environmental sensors (APC NetBotz, AKCP) — temp, humidity, leak
  - CRAC/CRAH units (Emerson Liebert, Schneider) — cooling metrics
  - Generators, transfer switches

Standard MIBs:
  UPS-MIB (RFC 1628), ENTITY-MIB, IF-MIB
  Vendor: PowerNet-MIB (APC), LIEBERT-GP (Emerson)

Usage:
  python driver.py --config ../config/site.yaml
  python driver.py --config ../config/site.yaml --simulate
"""

import argparse
import logging
import math
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional

import requests
import yaml

log = logging.getLogger("surds.snmp")

# =============================================================================
# OID Mapping
# =============================================================================

@dataclass
class SNMPOid:
    """An SNMP OID -> WorldGraph property mapping."""
    oid: str               # e.g. "1.3.6.1.2.1.33.1.2.7.0" (UPS battery runtime)
    entity_id: str
    property_key: str
    unit: str = ""
    transform: Optional[str] = None
    data_type: str = "gauge"  # gauge, counter, string, timeticks
    scale: float = 1.0        # multiply raw value by this
    last_value: Any = None
    last_read_ts: float = 0
    error_count: int = 0

@dataclass
class SNMPDevice:
    """A device reachable via SNMP."""
    host: str
    port: int
    name: str
    entity_id: str
    schema: str
    parent: str
    version: str             # "2c" or "3"
    community: str = "public"
    # SNMPv3 params
    username: str = ""
    auth_protocol: str = ""  # "MD5", "SHA", "SHA256"
    auth_password: str = ""
    priv_protocol: str = ""  # "DES", "AES128", "AES256"
    priv_password: str = ""
    poll_interval: float = 10.0
    oids: list[SNMPOid] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0


# =============================================================================
# SNMP Driver
# =============================================================================

class SNMPDriver:
    """
    Polls SNMP-managed devices (UPS, PDU, environmental sensors, network gear)
    and pushes to WorldGraph.
    """

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.default_poll = config["site"].get("poll_interval_s", 5)
        self.simulate = simulate
        self.transforms = config.get("transforms", {})
        self.devices: list[SNMPDevice] = []
        self._running = False
        self._sim_tick = 0

        snmp_cfg = config.get("snmp", {})
        for dev_cfg in snmp_cfg.get("devices", []):
            device = SNMPDevice(
                host=dev_cfg["host"],
                port=dev_cfg.get("port", 161),
                name=dev_cfg["name"],
                entity_id=dev_cfg["entity_id"],
                schema=dev_cfg.get("schema", ""),
                parent=dev_cfg.get("parent", ""),
                version=str(dev_cfg.get("version", "2c")),
                community=dev_cfg.get("community", "public"),
                username=dev_cfg.get("username", ""),
                auth_protocol=dev_cfg.get("auth_protocol", ""),
                auth_password=dev_cfg.get("auth_password", ""),
                priv_protocol=dev_cfg.get("priv_protocol", ""),
                priv_password=dev_cfg.get("priv_password", ""),
                poll_interval=dev_cfg.get("poll_interval_s", self.default_poll),
            )
            for oid_cfg in dev_cfg.get("oids", []):
                mapping = oid_cfg["map_to"]
                oid = SNMPOid(
                    oid=oid_cfg["oid"],
                    entity_id=oid_cfg.get("entity_id", dev_cfg["entity_id"]),
                    property_key=mapping["key"],
                    unit=mapping.get("unit", ""),
                    transform=mapping.get("transform"),
                    data_type=oid_cfg.get("type", "gauge"),
                    scale=oid_cfg.get("scale", 1.0),
                )
                device.oids.append(oid)
            self.devices.append(device)

        log.info(f"SNMP driver configured: {len(self.devices)} devices, "
                 f"{sum(len(d.oids) for d in self.devices)} OIDs")

    def poll_device(self, device: SNMPDevice):
        """Poll all OIDs from a single SNMP device."""
        if self.simulate:
            self._simulate_device(device)
            return

        try:
            from pysnmp.hlapi import (
                SnmpEngine, CommunityData, UsmUserData,
                UdpTransportTarget, ContextData, ObjectType, ObjectIdentity,
                getCmd, usmHMACSHAAuthProtocol, usmHMACMD5AuthProtocol,
                usmAesCfb128Protocol, usmDESPrivProtocol,
            )

            engine = SnmpEngine()

            if device.version == "3":
                auth_proto = {
                    "MD5": usmHMACMD5AuthProtocol,
                    "SHA": usmHMACSHAAuthProtocol,
                }.get(device.auth_protocol)
                priv_proto = {
                    "DES": usmDESPrivProtocol,
                    "AES128": usmAesCfb128Protocol,
                }.get(device.priv_protocol)
                creds = UsmUserData(
                    device.username,
                    device.auth_password or None,
                    device.priv_password or None,
                    authProtocol=auth_proto,
                    privProtocol=priv_proto,
                )
            else:
                creds = CommunityData(device.community)

            transport = UdpTransportTarget((device.host, device.port), timeout=3, retries=1)

            # Build OID list
            oid_objects = [ObjectType(ObjectIdentity(oid.oid)) for oid in device.oids]

            error_indication, error_status, error_index, var_binds = next(
                getCmd(engine, creds, transport, ContextData(), *oid_objects)
            )

            if error_indication:
                log.warning(f"SNMP error [{device.name}]: {error_indication}")
                device.online = False
                return
            if error_status:
                log.warning(f"SNMP error [{device.name}] at {error_index}: {error_status.prettyPrint()}")
                device.online = False
                return

            device.online = True
            for oid_obj, var_bind in zip(device.oids, var_binds):
                _, raw_value = var_bind
                try:
                    value = float(raw_value) * oid_obj.scale
                    value = self.apply_transform(value, oid_obj.transform)
                    oid_obj.last_value = value
                    oid_obj.last_read_ts = time.time()
                    oid_obj.error_count = 0
                    self.push_to_worldgraph(oid_obj.entity_id, oid_obj.property_key, value)
                except (ValueError, TypeError):
                    # String or non-numeric value
                    str_val = str(raw_value)
                    str_val = self.apply_transform(str_val, oid_obj.transform)
                    oid_obj.last_value = str_val
                    oid_obj.last_read_ts = time.time()
                    self.push_to_worldgraph(oid_obj.entity_id, oid_obj.property_key, str_val)

        except ImportError:
            log.warning("pysnmp not installed. Run: pip install pysnmp-lextudio")
            self.simulate = True
            self._simulate_device(device)
        except Exception as e:
            log.error(f"SNMP poll error [{device.name}]: {e}")
            device.online = False

        device.last_poll_ts = time.time()

    def _simulate_device(self, device: SNMPDevice):
        """Generate realistic SNMP values for simulation."""
        t = self._sim_tick
        device.online = True

        for oid in device.oids:
            phase = hash(f"{device.host}:{oid.oid}") % 100
            wave = math.sin((t + phase) * 0.1)
            noise = math.sin((t + phase) * 1.9) * 0.02
            key = oid.property_key

            # UPS values
            if "battery_pct" in key or "battery_capacity" in key:
                value = round(max(0, min(100, 95 + wave * 5)), 0)
            elif "battery_runtime" in key:
                value = round(max(0, 45 + wave * 15), 0)  # minutes
            elif "battery_voltage" in key:
                value = round(216 + wave * 8, 1)
            elif "battery_temp" in key:
                value = round(25 + wave * 3, 1)
            elif "input_voltage" in key:
                value = round(230 + wave * 10 + noise * 5, 1)
            elif "output_voltage" in key:
                value = round(230 + wave * 2, 1)
            elif "output_load" in key:
                value = round(max(0, min(100, 55 + wave * 15)), 0)
            elif "output_power" in key or "power_kw" in key:
                value = round(max(0, 12 + wave * 4), 1)
            elif "output_current" in key:
                value = round(max(0, 52 + wave * 12), 1)
            # PDU values
            elif "outlet_power" in key:
                value = round(max(0, 0.8 + wave * 0.3 + noise * 0.1), 2)
            elif "outlet_current" in key:
                value = round(max(0, 3.5 + wave * 1.2), 1)
            elif "total_energy" in key:
                value = round(5000 + t * 0.02, 1)
            # Environmental
            elif "temp" in key:
                value = round(22 + wave * 3 + noise * 2, 1)
            elif "humidity" in key:
                value = round(max(0, min(100, 45 + wave * 10)), 0)
            elif "leak" in key or "water" in key:
                value = 0  # no leak
            elif "status" in key:
                value = "normal"
            elif "transfer_cause" in key:
                value = "noTransfer"
            else:
                value = round(50 + wave * 20, 1)

            oid.last_value = value
            oid.last_read_ts = time.time()
            self.push_to_worldgraph(oid.entity_id, oid.property_key, value)

        device.last_poll_ts = time.time()

    def apply_transform(self, value: Any, transform_name: Optional[str]) -> Any:
        if transform_name is None or value is None:
            return value
        spec = self.transforms.get(transform_name)
        if not spec:
            return value
        t = spec.get("type")
        if t == "scale":
            return float(value) * spec.get("factor", 1.0)
        if t == "clamp":
            return max(spec.get("min", float("-inf")),
                       min(spec.get("max", float("inf")), float(value)))
        if t == "map":
            vals = spec.get("values", {})
            return vals.get(str(value), vals.get(int(value) if isinstance(value, (int, float, bool)) else value, value))
        return value

    def push_to_worldgraph(self, entity_id: str, key: str, value: Any) -> bool:
        if not entity_id:
            return False
        try:
            url = f"{self.api_url}/entity/{entity_id}/property"
            resp = requests.post(url, json={"key": key, "value": value}, timeout=3)
            return resp.status_code == 200
        except Exception as e:
            log.debug(f"Push failed {entity_id}.{key}: {e}")
            return False

    def run(self):
        """Main polling loop."""
        self._running = True
        log.info(f"SNMP driver entering poll loop ({len(self.devices)} devices)")

        # Mark all devices online in simulate
        if self.simulate:
            log.info("SNMP driver running in SIMULATE mode")
            for d in self.devices:
                d.online = True

        while self._running:
            now = time.time()
            for device in self.devices:
                if now - device.last_poll_ts >= device.poll_interval:
                    self.poll_device(device)

            self._sim_tick += 1
            time.sleep(0.5)

        log.info("SNMP driver stopped")

    def stop(self):
        self._running = False

    def status(self) -> dict:
        return {
            "protocol": "snmp",
            "simulate": self.simulate,
            "devices": len(self.devices),
            "online": sum(1 for d in self.devices if d.online),
            "oids": sum(len(d.oids) for d in self.devices),
            "device_list": [
                {
                    "name": d.name,
                    "host": d.host,
                    "online": d.online,
                    "oids": len(d.oids),
                    "last_poll": d.last_poll_ts,
                }
                for d in self.devices
            ],
        }


# =============================================================================
# CLI
# =============================================================================

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Surds SNMP Ingress Driver")
    parser.add_argument("--config", default="../config/site.yaml")
    parser.add_argument("--simulate", action="store_true")
    parser.add_argument("--verbose", "-v", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(name)s] %(levelname)s: %(message)s",
    )

    with open(args.config) as f:
        config = yaml.safe_load(f)

    driver = SNMPDriver(config, simulate=args.simulate)
    try:
        driver.run()
    except KeyboardInterrupt:
        driver.stop()
