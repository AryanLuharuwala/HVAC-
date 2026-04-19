"""
Surds IEC 61850 Ingress Driver
================================
Reads substation measurements and protection status from IEC 61850 IEDs
(Intelligent Electronic Devices) via MMS protocol and pushes to WorldGraph.

Dependencies: libiec61850 Python bindings (or iec61850 pip package)

IEC 61850 data model:
  Logical Device / Logical Node / Data Object / Data Attribute
  Example: MEAS/MMXU1.TotW.mag.f = Total watts, magnitude, float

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

log = logging.getLogger("surds.iec61850")

# ═══════════════════════════════════════════════════════════════════════════════
# Point Mapping
# ═══════════════════════════════════════════════════════════════════════════════

@dataclass
class IEC61850Point:
    """An IEC 61850 data reference → WorldGraph property."""
    reference: str          # e.g. "MEAS/MMXU1.TotW.mag.f"
    fc: str                 # functional constraint: MX (measured), ST (status), CF (config)
    entity_id: str
    property_key: str
    unit: str = ""
    transform: Optional[str] = None
    last_value: Any = None
    last_read_ts: float = 0
    error_count: int = 0

@dataclass
class IEC61850Device:
    """An IEC 61850 IED (protection relay, meter, etc.)."""
    host: str
    port: int
    name: str
    entity_id: str
    schema: str
    parent: str
    points: list[IEC61850Point] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0
    connection: Any = None

# ═══════════════════════════════════════════════════════════════════════════════
# IEC 61850 Driver
# ═══════════════════════════════════════════════════════════════════════════════

class IEC61850Driver:

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.poll_interval = config["site"].get("poll_interval_s", 5)
        self.simulate = simulate
        self.transforms = config.get("transforms", {})
        self.devices: list[IEC61850Device] = []
        self._running = False
        self._sim_tick = 0

        iec_cfg = config.get("iec61850", {})
        for dev_cfg in iec_cfg.get("devices", []):
            device = IEC61850Device(
                host=dev_cfg["host"],
                port=dev_cfg.get("port", 102),
                name=dev_cfg["name"],
                entity_id=dev_cfg["entity_id"],
                schema=dev_cfg.get("schema", "substation"),
                parent=dev_cfg.get("parent", ""),
            )
            for pt_cfg in dev_cfg.get("points", []):
                mapping = pt_cfg["map_to"]
                point = IEC61850Point(
                    reference=pt_cfg["ref"],
                    fc=pt_cfg.get("fc", "MX"),
                    entity_id=dev_cfg["entity_id"],
                    property_key=mapping["key"],
                    unit=mapping.get("unit", ""),
                    transform=mapping.get("transform"),
                )
                device.points.append(point)
            self.devices.append(device)

        log.info(f"IEC 61850 driver configured: {len(self.devices)} IEDs, "
                 f"{sum(len(d.points) for d in self.devices)} points")

    def connect_device(self, device: IEC61850Device) -> bool:
        if self.simulate:
            device.online = True
            return True

        try:
            import pyiec61850 as iec61850
            con = iec61850.IedConnection_create()
            error = iec61850.IedConnection_connect(con, device.host, device.port)
            if error != 0:
                log.error(f"IEC 61850 connect error code {error} for {device.name}")
                device.online = False
                return False
            device.connection = con
            device.online = True
            log.info(f"Connected to IED: {device.name} at {device.host}:{device.port}")
            return True
        except ImportError:
            log.error("pyiec61850 bindings not installed.")
            log.error("Install libiec61850 and its Python wrapper, or use --simulate")
            self.simulate = True
            device.online = True
            return True
        except Exception as e:
            log.error(f"IEC 61850 connect to {device.name}: {e}")
            device.online = False
            return False

    def connect_all(self):
        if self.simulate:
            log.info("IEC 61850 driver running in SIMULATE mode")
            for d in self.devices:
                d.online = True
            return
        for device in self.devices:
            self.connect_device(device)

    def disconnect_all(self):
        for device in self.devices:
            if device.connection:
                try:
                    import pyiec61850 as iec61850
                    iec61850.IedConnection_close(device.connection)
                    iec61850.IedConnection_destroy(device.connection)
                except Exception:
                    pass
                device.connection = None

    def read_point(self, device: IEC61850Device, point: IEC61850Point) -> Any:
        if self.simulate:
            return self._simulate_value(device, point)

        if not device.connection or not device.online:
            return None

        try:
            import pyiec61850 as iec61850
            if point.fc == "MX":
                # Measured value — float; returns [value, error]
                val, err = iec61850.IedConnection_readFloatValue(device.connection, point.reference, 0)  # MX=0
                if err != 0:
                    raise RuntimeError(f"MMS read error {err}")
                value = val
            elif point.fc == "ST":
                # Status value — bool; returns [value, error]
                val, err = iec61850.IedConnection_readBooleanValue(device.connection, point.reference, 3)  # ST=3
                if err != 0:
                    raise RuntimeError(f"MMS read error {err}")
                value = val
            else:
                val, err = iec61850.IedConnection_readFloatValue(device.connection, point.reference, 0)
                if err != 0:
                    raise RuntimeError(f"MMS read error {err}")
                value = val
            point.error_count = 0
            return value
        except Exception as e:
            point.error_count += 1
            if point.error_count <= 3:
                log.warning(f"Read failed [{device.name}] {point.reference}: {e}")
            return None

    def _simulate_value(self, device: IEC61850Device, point: IEC61850Point) -> Any:
        t = self._sim_tick
        phase = hash(point.reference) % 100
        wave = math.sin((t + phase) * 0.12)
        key = point.property_key

        # Status values
        if point.fc == "ST":
            if "breaker" in key:
                return 2  # closed
            if "trip" in key or "fault" in key:
                return False
            return True

        # Measured values
        if "power" in key and "kw" in key:
            return round(max(0, 450 + wave * 120), 1)
        if "power" in key and "kvar" in key:
            return round(max(0, 80 + wave * 30), 1)
        if "voltage" in key:
            return round(11000 + wave * 200, 0)  # 11kV
        if "current" in key:
            return round(max(0, 25 + wave * 8), 2)
        if "frequency" in key:
            return round(50.0 + wave * 0.05, 3)

        return round(100 + wave * 50, 1)

    def apply_transform(self, value: Any, transform_name: Optional[str]) -> Any:
        if transform_name is None or value is None:
            return value
        spec = self.transforms.get(transform_name)
        if not spec:
            return value
        t = spec.get("type")
        if t == "scale":
            return float(value) * spec.get("factor", 1.0)
        if t == "map":
            mapping = spec.get("values", {})
            return mapping.get(value, mapping.get(str(value), value))
        return value

    def push_to_worldgraph(self, entity_id: str, key: str, value: Any) -> bool:
        if not entity_id:
            return False
        try:
            url = f"{self.api_url}/entity/{entity_id}/property"
            resp = requests.post(url, json={"key": key, "value": value}, timeout=2)
            return resp.status_code == 200
        except requests.RequestException:
            return False

    def poll_once(self):
        total_reads, total_pushes = 0, 0
        for device in self.devices:
            for point in device.points:
                raw = self.read_point(device, point)
                if raw is None:
                    continue
                value = self.apply_transform(raw, point.transform)
                point.last_value = value
                point.last_read_ts = time.time()
                total_reads += 1
                if self.push_to_worldgraph(point.entity_id, point.property_key, value):
                    total_pushes += 1
            device.last_poll_ts = time.time()
            device.online = all(p.error_count < 5 for p in device.points)
        self._sim_tick += 1
        return total_reads, total_pushes

    def run(self):
        self._running = True
        self.connect_all()
        log.info(f"IEC 61850 ingress started — polling every {self.poll_interval}s")
        while self._running:
            try:
                reads, pushes = self.poll_once()
                log.debug(f"Poll: {reads} reads, {pushes} pushes")
            except Exception as e:
                log.error(f"Poll error: {e}")
            time.sleep(self.poll_interval)
        self.disconnect_all()

    def stop(self):
        self._running = False

    def status(self) -> dict:
        return {
            "protocol": "iec61850",
            "simulate": self.simulate,
            "devices": [
                {"name": d.name, "host": d.host, "online": d.online,
                 "points": len(d.points), "last_poll": d.last_poll_ts}
                for d in self.devices
            ],
        }


def main():
    parser = argparse.ArgumentParser(description="Surds IEC 61850 Ingress Driver")
    parser.add_argument("--config", default="../config/site.yaml")
    parser.add_argument("--simulate", action="store_true")
    parser.add_argument("--verbose", "-v", action="store_true")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(name)s] %(levelname)s: %(message)s",
    )

    with open(Path(args.config)) as f:
        config = yaml.safe_load(f)

    driver = IEC61850Driver(config, simulate=args.simulate)
    try:
        driver.run()
    except KeyboardInterrupt:
        driver.stop()


if __name__ == "__main__":
    main()
