"""
Surds OPC-UA Ingress Driver
=============================
Reads data from OPC-UA servers (typically SCADA, PLC, DCS systems)
and pushes to WorldGraph.

Dependencies: opcua (pip install opcua) or asyncua (pip install asyncua)

OPC-UA is used in industrial automation for:
  - Chiller plant controllers (Carrier/Trane/York)
  - Building automation servers (Honeywell, Schneider EcoStruxure)
  - SCADA systems (Siemens WinCC OA, Ignition)
  - PLC data (Siemens S7, Allen-Bradley)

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

log = logging.getLogger("surds.opcua")

# =============================================================================
# Node Mapping
# =============================================================================

@dataclass
class OPCNode:
    """An OPC-UA node -> WorldGraph property mapping."""
    node_id: str           # e.g. "ns=2;s=Chiller1.SupplyTemp"
    entity_id: str
    property_key: str
    unit: str = ""
    transform: Optional[str] = None
    data_type: str = "float"   # float, int, bool, string
    last_value: Any = None
    last_read_ts: float = 0
    error_count: int = 0

@dataclass
class OPCServer:
    """An OPC-UA server endpoint."""
    url: str               # e.g. "opc.tcp://192.168.1.100:4840"
    name: str
    entity_id: str         # root entity this server maps to
    schema: str
    parent: str
    security_mode: str     # "None", "Sign", "SignAndEncrypt"
    username: str = ""
    password: str = ""
    certificate: str = ""
    private_key: str = ""
    poll_interval: float = 5.0
    nodes: list[OPCNode] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0
    client: Any = None     # opcua.Client


# =============================================================================
# OPC-UA Driver
# =============================================================================

class OPCUADriver:
    """
    Connects to OPC-UA servers, subscribes or polls node values,
    and pushes to WorldGraph via REST API.
    """

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.default_poll = config["site"].get("poll_interval_s", 5)
        self.simulate = simulate
        self.transforms = config.get("transforms", {})
        self.servers: list[OPCServer] = []
        self._running = False
        self._sim_tick = 0

        opcua_cfg = config.get("opcua", {})
        for srv_cfg in opcua_cfg.get("servers", []):
            server = OPCServer(
                url=srv_cfg["url"],
                name=srv_cfg["name"],
                entity_id=srv_cfg["entity_id"],
                schema=srv_cfg.get("schema", ""),
                parent=srv_cfg.get("parent", ""),
                security_mode=srv_cfg.get("security_mode", "None"),
                username=srv_cfg.get("username", ""),
                password=srv_cfg.get("password", ""),
                certificate=srv_cfg.get("certificate", ""),
                private_key=srv_cfg.get("private_key", ""),
                poll_interval=srv_cfg.get("poll_interval_s", self.default_poll),
            )
            for node_cfg in srv_cfg.get("nodes", []):
                mapping = node_cfg["map_to"]
                node = OPCNode(
                    node_id=node_cfg["node_id"],
                    entity_id=node_cfg.get("entity_id", srv_cfg["entity_id"]),
                    property_key=mapping["key"],
                    unit=mapping.get("unit", ""),
                    transform=mapping.get("transform"),
                    data_type=node_cfg.get("type", "float"),
                )
                server.nodes.append(node)
            self.servers.append(server)

        log.info(f"OPC-UA driver configured: {len(self.servers)} servers, "
                 f"{sum(len(s.nodes) for s in self.servers)} nodes")

    def connect_server(self, server: OPCServer) -> bool:
        """Connect to an OPC-UA server."""
        if self.simulate:
            server.online = True
            return True
        try:
            from opcua import Client as OPCClient
            client = OPCClient(server.url)
            if server.security_mode != "None":
                if server.certificate and server.private_key:
                    client.set_security_string(
                        f"Basic256Sha256,{server.security_mode},"
                        f"{server.certificate},{server.private_key}"
                    )
                if server.username:
                    client.set_user(server.username)
                    client.set_password(server.password)
            client.connect()
            server.client = client
            server.online = True
            log.info(f"Connected to OPC-UA server: {server.name} at {server.url}")
            return True
        except ImportError:
            log.warning("opcua library not installed. Run: pip install opcua")
            self.simulate = True
            server.online = True
            return True
        except Exception as e:
            log.error(f"OPC-UA connect to {server.name}: {e}")
            server.online = False
            return False

    def connect_all(self):
        if self.simulate:
            log.info("OPC-UA driver running in SIMULATE mode")
            for s in self.servers:
                s.online = True
            return
        for server in self.servers:
            self.connect_server(server)

    def disconnect_all(self):
        for server in self.servers:
            if server.client:
                try:
                    server.client.disconnect()
                except Exception:
                    pass

    def read_node(self, server: OPCServer, node: OPCNode) -> Any:
        """Read a value from an OPC-UA node."""
        if self.simulate:
            return self._simulate_node(server, node)

        if not server.client or not server.online:
            return None

        try:
            ua_node = server.client.get_node(node.node_id)
            value = ua_node.get_value()
            node.error_count = 0
            return value
        except Exception as e:
            node.error_count += 1
            if node.error_count <= 3:
                log.warning(f"OPC-UA read failed [{server.name}] {node.node_id}: {e}")
            return None

    def _simulate_node(self, server: OPCServer, node: OPCNode) -> Any:
        """Generate realistic OPC-UA values for simulation."""
        t = self._sim_tick
        phase = hash(f"{server.url}:{node.node_id}") % 100
        wave = math.sin((t + phase) * 0.12)
        noise = math.sin((t + phase) * 2.1) * 0.015

        key = node.property_key

        # Chiller values
        if "supply_temp" in key:
            return round(7.0 + wave * 1.5 + noise * 2, 1)
        if "return_temp" in key:
            return round(12.0 + wave * 2.0 + noise * 2, 1)
        if "condenser_temp" in key:
            return round(35.0 + wave * 3.0, 1)
        if "power_kw" in key or "active_power" in key:
            return round(max(0, 150 + wave * 40), 1)
        if "cop" in key:
            return round(max(1.0, 4.5 + wave * 0.8), 2)
        if "flow_rate" in key:
            return round(max(0, 250 + wave * 30), 1)
        if "pressure" in key:
            return round(max(0, 8.5 + wave * 1.5 + noise * 2), 2)
        if "speed" in key or "frequency" in key:
            return round(max(0, 45 + wave * 10), 1)
        if "status" in key:
            return "running" if wave > -0.5 else "standby"
        if "setpoint" in key:
            return round(7.0 + wave * 0.5, 1)
        if "alarm" in key or "fault" in key:
            return False
        if "hours" in key:
            return round(12500 + t * 0.001, 0)
        if "load" in key:
            return round(max(0, min(100, 65 + wave * 20)), 1)

        # Generic
        if node.data_type == "bool":
            return wave > 0
        if node.data_type == "int":
            return int(50 + wave * 25)
        return round(50 + wave * 25, 2)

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

    def poll_server(self, server: OPCServer):
        """Poll all nodes from a single OPC-UA server."""
        for node in server.nodes:
            value = self.read_node(server, node)
            if value is not None:
                value = self.apply_transform(value, node.transform)
                node.last_value = value
                node.last_read_ts = time.time()
                self.push_to_worldgraph(node.entity_id, node.property_key, value)
        server.last_poll_ts = time.time()

    def run(self):
        """Main polling loop."""
        self._running = True
        self.connect_all()

        log.info(f"OPC-UA driver entering poll loop ({len(self.servers)} servers)")
        while self._running:
            now = time.time()
            for server in self.servers:
                if not server.online:
                    self.connect_server(server)
                    continue
                if now - server.last_poll_ts >= server.poll_interval:
                    try:
                        self.poll_server(server)
                    except Exception as e:
                        log.error(f"OPC-UA poll error [{server.name}]: {e}")
                        server.online = False

            self._sim_tick += 1
            time.sleep(0.5)

        self.disconnect_all()
        log.info("OPC-UA driver stopped")

    def stop(self):
        self._running = False

    def status(self) -> dict:
        return {
            "protocol": "opcua",
            "simulate": self.simulate,
            "servers": len(self.servers),
            "online": sum(1 for s in self.servers if s.online),
            "nodes": sum(len(s.nodes) for s in self.servers),
            "devices": [
                {
                    "name": s.name,
                    "url": s.url,
                    "online": s.online,
                    "nodes": len(s.nodes),
                    "last_poll": s.last_poll_ts,
                }
                for s in self.servers
            ],
        }


# =============================================================================
# CLI
# =============================================================================

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Surds OPC-UA Ingress Driver")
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

    driver = OPCUADriver(config, simulate=args.simulate)
    try:
        driver.run()
    except KeyboardInterrupt:
        driver.stop()
