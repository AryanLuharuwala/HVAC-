"""
Surds BACnet Ingress Driver
============================
Reads HVAC points (AHU/PAHU/Chiller/VAV) from BACnet/IP controllers
and pushes them into the WorldGraph via REST API.

Dependencies: BAC0 (pip install BAC0)
  BAC0 wraps bacpypes — handles BACnet/IP discovery, COV subscriptions,
  and point reads. Works with Siemens Apogee/PXC, Johnson Metasys,
  Honeywell Tridium, etc.

Usage:
  python driver.py --config ../config/site.yaml
  python driver.py --config ../config/site.yaml --simulate  # fake data for testing
"""

import argparse
import json
import logging
import math
import struct
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional

import requests
import yaml

log = logging.getLogger("surds.bacnet")

# ═══════════════════════════════════════════════════════════════════════════════
# Point Mapping
# ═══════════════════════════════════════════════════════════════════════════════

@dataclass
class BACnetPoint:
    """A single BACnet object → WorldGraph property mapping."""
    object_type: str        # analogInput, analogOutput, analogValue, binaryInput, binaryOutput
    instance: int
    bacnet_property: str    # usually "presentValue"
    entity_id: str          # target entity in WorldGraph
    property_key: str       # property name to set
    transform: Optional[str] = None
    last_value: Any = None
    last_read_ts: float = 0
    error_count: int = 0

@dataclass
class BACnetDevice:
    """A physical BACnet device with its point list."""
    device_id: int
    ip: str
    name: str
    points: list[BACnetPoint] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0

# ═══════════════════════════════════════════════════════════════════════════════
# Transforms
# ═══════════════════════════════════════════════════════════════════════════════

class Transforms:
    """Value transformations from BACnet readings to WorldGraph properties."""

    def __init__(self, transform_config: dict):
        self.config = transform_config or {}

    def apply(self, value: Any, transform_name: Optional[str]) -> Any:
        if transform_name is None or value is None:
            return value
        spec = self.config.get(transform_name)
        if not spec:
            log.warning(f"Unknown transform: {transform_name}")
            return value

        t = spec.get("type")
        if t == "map":
            mapping = spec.get("values", {})
            # Try exact match, then string match
            if value in mapping:
                return mapping[value]
            if str(value) in mapping:
                return mapping[str(value)]
            return value
        elif t == "scale":
            factor = spec.get("factor", 1.0)
            return float(value) * factor
        elif t == "clamp":
            lo, hi = spec.get("min", float("-inf")), spec.get("max", float("inf"))
            return max(lo, min(hi, float(value)))
        return value

# ═══════════════════════════════════════════════════════════════════════════════
# BACnet Driver
# ═══════════════════════════════════════════════════════════════════════════════

class BACnetDriver:
    """
    Connects to BACnet/IP network, reads points, pushes to WorldGraph.

    In production: uses BAC0 library for real BACnet communication.
    In simulate mode: generates realistic fake data for development.
    """

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.poll_interval = config["site"].get("poll_interval_s", 5)
        self.simulate = simulate
        self.transforms = Transforms(config.get("transforms", {}))
        self.devices: list[BACnetDevice] = []
        self.bacnet = None  # BAC0 connection
        self._running = False
        self._sim_tick = 0

        # Parse device configs
        bacnet_cfg = config.get("bacnet", {})
        self.interface = bacnet_cfg.get("interface", "192.168.1.100/24")

        for dev_cfg in bacnet_cfg.get("devices", []):
            if dev_cfg.get("multi_zone"):
                # Multi-zone controller: skip for now (complex mapping)
                continue
            device = BACnetDevice(
                device_id=dev_cfg["device_id"],
                ip=dev_cfg["ip"],
                name=dev_cfg["name"],
            )
            entity_id = dev_cfg.get("entity_id", "")
            for pt_cfg in dev_cfg.get("points", []):
                obj = pt_cfg["object"]
                mapping = pt_cfg["map_to"]
                point = BACnetPoint(
                    object_type=obj["type"],
                    instance=obj["instance"],
                    bacnet_property=pt_cfg.get("property", "presentValue"),
                    entity_id=entity_id,
                    property_key=mapping["key"],
                    transform=mapping.get("transform"),
                )
                device.points.append(point)
            self.devices.append(device)

        log.info(f"BACnet driver configured: {len(self.devices)} devices, "
                 f"{sum(len(d.points) for d in self.devices)} points")

    def connect(self):
        """Initialize BACnet/IP stack."""
        if self.simulate:
            log.info("BACnet driver running in SIMULATE mode")
            return

        try:
            import BAC0
            self.bacnet = BAC0.connect(ip=self.interface)
            log.info(f"BACnet/IP connected on {self.interface}")
        except ImportError:
            log.error("BAC0 not installed. Run: pip install BAC0")
            log.error("Falling back to simulate mode")
            self.simulate = True
        except Exception as e:
            log.error(f"BACnet connect failed: {e}")
            log.error("Falling back to simulate mode")
            self.simulate = True

    def disconnect(self):
        if self.bacnet:
            try:
                self.bacnet.disconnect()
            except Exception:
                pass

    def read_point(self, device: BACnetDevice, point: BACnetPoint) -> Any:
        """Read a single BACnet point from the network."""
        if self.simulate:
            return self._simulate_value(device, point)

        try:
            # BAC0 read format: "ip objectType instance property"
            addr = f"{device.ip} {point.object_type} {point.instance} {point.bacnet_property}"
            value = self.bacnet.read(addr)
            point.error_count = 0
            return value
        except Exception as e:
            point.error_count += 1
            if point.error_count <= 3:
                log.warning(f"Read failed [{device.name}] {point.object_type}:{point.instance}: {e}")
            return None

    def _simulate_value(self, device: BACnetDevice, point: BACnetPoint) -> Any:
        """Generate realistic fake values based on object type and property key."""
        t = self._sim_tick
        key = point.property_key

        # Binary objects
        if point.object_type.startswith("binary"):
            if "alarm" in key or "fault" in key:
                return 0  # no alarm
            return 1  # running

        # Analog values — simulate with sinusoidal drift
        phase = hash(f"{device.device_id}:{point.instance}") % 100
        wave = math.sin((t + phase) * 0.1)

        if "temp" in key and "supply" in key:
            return round(14.0 + wave * 1.5, 1)    # supply air 12.5-15.5°C
        if "temp" in key and "return" in key:
            return round(24.0 + wave * 2.0, 1)     # return air 22-26°C
        if "temp" in key and "mixed" in key:
            return round(18.0 + wave * 2.0, 1)
        if "temp" in key:
            return round(22.0 + wave * 3.0, 1)
        if "humidity" in key:
            return round(45.0 + wave * 10.0, 1)
        if "co2" in key:
            return round(450 + wave * 150, 0)
        if "pressure" in key or "static" in key or "dp" in key:
            return round(250 + wave * 50, 0)
        if "damper" in key or "valve" in key:
            return round(max(0, min(100, 50 + wave * 30)), 1)
        if "speed" in key:
            return round(max(0, min(100, 60 + wave * 20)), 1)
        if "cfm" in key:
            return round(max(0, 2000 + wave * 500), 0)
        if "cop" in key:
            return round(3.5 + wave * 0.5, 2)
        if "power" in key:
            return round(max(0, 85 + wave * 15), 1)

        return round(50 + wave * 25, 1)  # generic

    def push_to_worldgraph(self, entity_id: str, key: str, value: Any) -> bool:
        """POST property update to WorldGraph REST API."""
        if entity_id is None or entity_id == "":
            return False
        try:
            url = f"{self.api_url}/entity/{entity_id}/property"
            payload = {"key": key}
            if isinstance(value, (int, float)):
                payload["value"] = value
            elif isinstance(value, bool):
                payload["value"] = value
            else:
                payload["value"] = str(value)

            resp = requests.post(url, json=payload, timeout=2)
            return resp.status_code == 200
        except requests.RequestException as e:
            log.debug(f"Push failed {entity_id}.{key}: {e}")
            return False

    def ensure_entity_exists(self, device: BACnetDevice, schema: str, parent: str):
        """Create the entity in WorldGraph if it doesn't exist."""
        entity_id = device.points[0].entity_id if device.points else None
        if not entity_id:
            return
        try:
            resp = requests.get(f"{self.api_url}/entity/{entity_id}", timeout=2)
            if resp.status_code == 200:
                return  # already exists
        except Exception:
            pass
        # Create it
        try:
            payload = {
                "id": entity_id,
                "schema": schema,
                "parent": parent,
                "properties": {"label": device.name, "status": "online"},
                "principal": "ingress-bacnet",
            }
            requests.post(f"{self.api_url}/entity", json=payload, timeout=2)
            log.info(f"Created entity {entity_id} ({schema})")
        except Exception as e:
            log.warning(f"Failed to create entity {entity_id}: {e}")

    def poll_once(self):
        """Read all points from all devices and push to WorldGraph."""
        total_reads = 0
        total_pushes = 0

        for device in self.devices:
            for point in device.points:
                raw_value = self.read_point(device, point)
                if raw_value is None:
                    continue

                value = self.transforms.apply(raw_value, point.transform)
                point.last_value = value
                point.last_read_ts = time.time()
                total_reads += 1

                if self.push_to_worldgraph(point.entity_id, point.property_key, value):
                    total_pushes += 1

            device.online = all(p.error_count == 0 for p in device.points)
            device.last_poll_ts = time.time()

        self._sim_tick += 1
        return total_reads, total_pushes

    def run(self):
        """Main poll loop."""
        self._running = True
        self.connect()

        log.info(f"BACnet ingress started — polling every {self.poll_interval}s")
        while self._running:
            try:
                reads, pushes = self.poll_once()
                online = sum(1 for d in self.devices if d.online)
                log.debug(f"Poll: {reads} reads, {pushes} pushes, {online}/{len(self.devices)} devices online")
            except Exception as e:
                log.error(f"Poll error: {e}")

            time.sleep(self.poll_interval)

        self.disconnect()

    def stop(self):
        self._running = False

    def status(self) -> dict:
        """Return driver status for monitoring."""
        return {
            "protocol": "bacnet",
            "simulate": self.simulate,
            "devices": [
                {
                    "name": d.name,
                    "ip": d.ip,
                    "device_id": d.device_id,
                    "online": d.online,
                    "points": len(d.points),
                    "last_poll": d.last_poll_ts,
                }
                for d in self.devices
            ],
        }


# ═══════════════════════════════════════════════════════════════════════════════
# CLI
# ═══════════════════════════════════════════════════════════════════════════════

def main():
    parser = argparse.ArgumentParser(description="Surds BACnet Ingress Driver")
    parser.add_argument("--config", default="../config/site.yaml", help="Path to site config")
    parser.add_argument("--simulate", action="store_true", help="Generate fake data (no real BACnet)")
    parser.add_argument("--verbose", "-v", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(name)s] %(levelname)s: %(message)s",
    )

    config_path = Path(args.config)
    if not config_path.exists():
        log.error(f"Config not found: {config_path}")
        sys.exit(1)

    with open(config_path) as f:
        config = yaml.safe_load(f)

    driver = BACnetDriver(config, simulate=args.simulate)

    try:
        driver.run()
    except KeyboardInterrupt:
        log.info("Shutting down BACnet driver")
        driver.stop()


if __name__ == "__main__":
    main()
