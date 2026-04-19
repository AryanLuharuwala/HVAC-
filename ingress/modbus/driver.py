"""
Surds Modbus TCP Ingress Driver
================================
Reads electrical meter registers (Siemens SENTRON PAC / 7KM series)
via Modbus TCP and pushes to WorldGraph.

Dependencies: pymodbus (pip install pymodbus)

Meter register maps:
  PAC3200: Siemens manual A5E01168664D (publicly available)
  7KM2200: Siemens manual A5E02316180C

Usage:
  python driver.py --config ../config/site.yaml
  python driver.py --config ../config/site.yaml --simulate
"""

import argparse
import logging
import math
import struct
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional

import requests
import yaml

log = logging.getLogger("surds.modbus")

# ═══════════════════════════════════════════════════════════════════════════════
# Register Decoding
# ═══════════════════════════════════════════════════════════════════════════════

def decode_float32(registers: list) -> float:
    """Decode IEEE 754 float32 from two Modbus registers (big-endian)."""
    if len(registers) < 2:
        return 0.0
    raw = struct.pack(">HH", registers[0], registers[1])
    return struct.unpack(">f", raw)[0]

def decode_float64(registers: list) -> float:
    """Decode IEEE 754 float64 from four Modbus registers (big-endian)."""
    if len(registers) < 4:
        return 0.0
    raw = struct.pack(">HHHH", registers[0], registers[1], registers[2], registers[3])
    return struct.unpack(">d", raw)[0]

def decode_uint32(registers: list) -> int:
    """Decode unsigned 32-bit integer from two registers."""
    if len(registers) < 2:
        return 0
    return (registers[0] << 16) | registers[1]

def decode_int16(registers: list) -> int:
    """Decode signed 16-bit integer from one register."""
    if len(registers) < 1:
        return 0
    val = registers[0]
    if val >= 0x8000:
        val -= 0x10000
    return val

DECODERS = {
    "float32": decode_float32,
    "float64": decode_float64,
    "uint32": decode_uint32,
    "int16": decode_int16,
}

# ═══════════════════════════════════════════════════════════════════════════════
# Point Mapping
# ═══════════════════════════════════════════════════════════════════════════════

@dataclass
class ModbusRegister:
    """A Modbus register group → WorldGraph property mapping."""
    address: int
    count: int
    data_type: str          # float32, float64, uint32, int16
    entity_id: str
    property_key: str
    unit: str = ""
    transform: Optional[str] = None
    last_value: Any = None
    last_read_ts: float = 0
    error_count: int = 0

@dataclass
class ModbusDevice:
    """A physical Modbus TCP device."""
    host: str
    port: int
    slave_id: int
    name: str
    entity_id: str
    schema: str
    parent: str
    model: str
    poll_interval: float
    registers: list[ModbusRegister] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0
    client: Any = None      # pymodbus ModbusTcpClient

# ═══════════════════════════════════════════════════════════════════════════════
# Modbus Driver
# ═══════════════════════════════════════════════════════════════════════════════

class ModbusDriver:
    """
    Connects to Modbus TCP electrical meters, reads registers,
    pushes decoded values to WorldGraph.
    """

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.default_poll = config["site"].get("poll_interval_s", 5)
        self.simulate = simulate
        self.transforms = config.get("transforms", {})
        self.devices: list[ModbusDevice] = []
        self._running = False
        self._sim_tick = 0

        modbus_cfg = config.get("modbus", {})
        for dev_cfg in modbus_cfg.get("devices", []):
            device = ModbusDevice(
                host=dev_cfg["host"],
                port=dev_cfg.get("port", 502),
                slave_id=dev_cfg.get("slave_id", 1),
                name=dev_cfg["name"],
                entity_id=dev_cfg["entity_id"],
                schema=dev_cfg.get("schema", "power_meter"),
                parent=dev_cfg.get("parent", ""),
                model=dev_cfg.get("model", "generic"),
                poll_interval=dev_cfg.get("poll_interval_s", self.default_poll),
            )
            for reg_cfg in dev_cfg.get("registers", []):
                mapping = reg_cfg["map_to"]
                reg = ModbusRegister(
                    address=reg_cfg["address"],
                    count=reg_cfg.get("count", 2),
                    data_type=reg_cfg.get("type", "float32"),
                    entity_id=dev_cfg["entity_id"],
                    property_key=mapping["key"],
                    unit=mapping.get("unit", ""),
                    transform=mapping.get("transform"),
                )
                device.registers.append(reg)
            self.devices.append(device)

        log.info(f"Modbus driver configured: {len(self.devices)} meters, "
                 f"{sum(len(d.registers) for d in self.devices)} registers")

    def connect_device(self, device: ModbusDevice) -> bool:
        """Open Modbus TCP connection to a single meter."""
        if self.simulate:
            device.online = True
            return True
        try:
            from pymodbus.client import ModbusTcpClient
            device.client = ModbusTcpClient(device.host, port=device.port, timeout=3)
            connected = device.client.connect()
            device.online = connected
            if connected:
                log.info(f"Connected to {device.name} at {device.host}:{device.port}")
            else:
                log.warning(f"Failed to connect to {device.name}")
            return connected
        except ImportError:
            log.error("pymodbus not installed. Run: pip install pymodbus")
            self.simulate = True
            device.online = True
            return True
        except Exception as e:
            log.error(f"Modbus connect to {device.name}: {e}")
            device.online = False
            return False

    def connect_all(self):
        """Connect to all configured meters."""
        if self.simulate:
            log.info("Modbus driver running in SIMULATE mode")
            for d in self.devices:
                d.online = True
            return

        for device in self.devices:
            self.connect_device(device)

    def disconnect_all(self):
        for device in self.devices:
            if device.client:
                try:
                    device.client.close()
                except Exception:
                    pass

    def read_register(self, device: ModbusDevice, reg: ModbusRegister) -> Any:
        """Read and decode a register group from a meter."""
        if self.simulate:
            return self._simulate_register(device, reg)

        if not device.client or not device.online:
            return None

        try:
            result = device.client.read_holding_registers(
                address=reg.address,
                count=reg.count,
                slave=device.slave_id,
            )
            if result.isError():
                reg.error_count += 1
                return None

            decoder = DECODERS.get(reg.data_type, decode_float32)
            value = decoder(result.registers)
            reg.error_count = 0
            return value
        except Exception as e:
            reg.error_count += 1
            if reg.error_count <= 3:
                log.warning(f"Read failed [{device.name}] reg {reg.address}: {e}")
            return None

    def _simulate_register(self, device: ModbusDevice, reg: ModbusRegister) -> float:
        """Generate realistic electrical meter values."""
        t = self._sim_tick
        phase = hash(f"{device.host}:{reg.address}") % 100
        wave = math.sin((t + phase) * 0.15)
        noise = math.sin((t + phase) * 1.7) * 0.02  # high-freq noise

        key = reg.property_key

        if "voltage" in key:
            if "l1_l2" in key or "l2_l3" in key or "l3_l1" in key:
                return round(415.0 + wave * 8.0 + noise * 5, 1)   # 3-phase line voltage
            return round(240.0 + wave * 5.0 + noise * 3, 1)       # phase voltage
        if "current" in key:
            base = 120 if "main" in device.name.lower() else 45
            return round(max(0, base + wave * base * 0.3 + noise * 5), 2)
        if "active_power" in key:
            base = 85 if "main" in device.name.lower() else 25
            return round(max(0, base + wave * base * 0.2), 2)
        if "reactive_power" in key:
            return round(max(0, 15 + wave * 8), 2)
        if "apparent_power" in key:
            return round(max(0, 90 + wave * 20), 2)
        if "power_factor" in key:
            return round(max(0, min(1, 0.92 + wave * 0.05)), 3)
        if "frequency" in key:
            return round(50.0 + noise * 0.1, 2)
        if "energy" in key:
            # Cumulative — always increasing
            base_kwh = 150000 + hash(device.entity_id) % 50000
            return round(base_kwh + t * 0.5, 1)

        return round(50 + wave * 25, 1)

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
            return max(spec.get("min", float("-inf")), min(spec.get("max", float("inf")), float(value)))
        return value

    def push_to_worldgraph(self, entity_id: str, key: str, value: Any) -> bool:
        if not entity_id:
            return False
        try:
            url = f"{self.api_url}/entity/{entity_id}/property"
            payload = {"key": key, "value": value}
            resp = requests.post(url, json=payload, timeout=2)
            return resp.status_code == 200
        except requests.RequestException:
            return False

    def poll_device(self, device: ModbusDevice) -> tuple[int, int]:
        """Poll all registers from one device."""
        reads, pushes = 0, 0
        for reg in device.registers:
            raw = self.read_register(device, reg)
            if raw is None:
                continue
            value = self.apply_transform(raw, reg.transform)

            # Sanity check — skip NaN/Inf
            if isinstance(value, float) and (math.isnan(value) or math.isinf(value)):
                continue

            reg.last_value = value
            reg.last_read_ts = time.time()
            reads += 1

            if self.push_to_worldgraph(reg.entity_id, reg.property_key, value):
                pushes += 1

        device.last_poll_ts = time.time()
        device.online = all(r.error_count < 5 for r in device.registers)
        return reads, pushes

    def run(self):
        """Main poll loop — each device has its own interval."""
        self._running = True
        self.connect_all()

        log.info(f"Modbus ingress started — {len(self.devices)} meters")

        # Track per-device next-poll time
        next_poll = {d.host: 0.0 for d in self.devices}

        while self._running:
            now = time.time()
            for device in self.devices:
                if now >= next_poll[device.host]:
                    try:
                        reads, pushes = self.poll_device(device)
                        log.debug(f"[{device.name}] {reads} reads, {pushes} pushes")
                    except Exception as e:
                        log.error(f"[{device.name}] poll error: {e}")
                        device.online = False
                    next_poll[device.host] = now + device.poll_interval

            self._sim_tick += 1
            time.sleep(0.5)  # tight loop but only polls when interval expires

        self.disconnect_all()

    def stop(self):
        self._running = False

    def status(self) -> dict:
        return {
            "protocol": "modbus",
            "simulate": self.simulate,
            "devices": [
                {
                    "name": d.name,
                    "host": d.host,
                    "model": d.model,
                    "online": d.online,
                    "registers": len(d.registers),
                    "last_poll": d.last_poll_ts,
                    "readings": {
                        r.property_key: {"value": r.last_value, "unit": r.unit}
                        for r in d.registers if r.last_value is not None
                    },
                }
                for d in self.devices
            ],
        }


# ═══════════════════════════════════════════════════════════════════════════════
# CLI
# ═══════════════════════════════════════════════════════════════════════════════

def main():
    parser = argparse.ArgumentParser(description="Surds Modbus TCP Ingress Driver")
    parser.add_argument("--config", default="../config/site.yaml")
    parser.add_argument("--simulate", action="store_true")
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

    driver = ModbusDriver(config, simulate=args.simulate)

    try:
        driver.run()
    except KeyboardInterrupt:
        log.info("Shutting down Modbus driver")
        driver.stop()


if __name__ == "__main__":
    main()
