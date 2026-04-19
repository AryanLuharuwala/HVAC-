"""
Surds M-Bus Ingress Driver
============================
Reads utility meters (water, gas, heat) via M-Bus (EN 13757)
through a TCP gateway and pushes to WorldGraph.

Dependencies: pyMeterBus (pip install pyMeterBus) or mbus-serial

M-Bus uses a master/slave architecture. Utility meters are typically
connected via RS-485 bus to a gateway that bridges to TCP/IP.

Usage:
  python driver.py --config ../config/site.yaml
  python driver.py --config ../config/site.yaml --simulate
"""

import argparse
import logging
import math
import socket
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional

import requests
import yaml

log = logging.getLogger("surds.mbus")

# ═══════════════════════════════════════════════════════════════════════════════
# Point Mapping
# ═══════════════════════════════════════════════════════════════════════════════

@dataclass
class MBusField:
    """An M-Bus VIF (Value Information Field) → WorldGraph mapping."""
    vif: str                # volume, volume_flow, energy, power, temperature
    entity_id: str
    property_key: str
    unit: str = ""
    last_value: Any = None
    last_read_ts: float = 0

@dataclass
class MBusDevice:
    """A physical M-Bus meter."""
    address: int
    name: str
    entity_id: str
    schema: str
    parent: str
    meter_type: str         # water, gas, heat
    fields: list[MBusField] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0

# ═══════════════════════════════════════════════════════════════════════════════
# M-Bus Driver
# ═══════════════════════════════════════════════════════════════════════════════

class MBusDriver:

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.poll_interval = config["site"].get("poll_interval_s", 30)  # M-Bus is slow
        self.simulate = simulate
        self.devices: list[MBusDevice] = []
        self._running = False
        self._sim_tick = 0

        mbus_cfg = config.get("mbus", {})
        gw = mbus_cfg.get("gateway", {})
        self.gateway_host = gw.get("host", "192.168.1.210")
        self.gateway_port = gw.get("port", 10001)

        for dev_cfg in mbus_cfg.get("devices", []):
            device = MBusDevice(
                address=dev_cfg["address"],
                name=dev_cfg["name"],
                entity_id=dev_cfg["entity_id"],
                schema=dev_cfg.get("schema", "utility_meter"),
                parent=dev_cfg.get("parent", ""),
                meter_type=dev_cfg.get("meter_type", "water"),
            )
            for f_cfg in dev_cfg.get("fields", []):
                mapping = f_cfg["map_to"]
                mf = MBusField(
                    vif=f_cfg["vif"],
                    entity_id=dev_cfg["entity_id"],
                    property_key=mapping["key"],
                    unit=mapping.get("unit", ""),
                )
                device.fields.append(mf)
            self.devices.append(device)

        log.info(f"M-Bus driver configured: {len(self.devices)} meters via "
                 f"gateway {self.gateway_host}:{self.gateway_port}")

    def _mbus_request(self, address: int) -> Optional[dict]:
        """
        Send M-Bus SND_NKE + REQ_UD2 to a meter via TCP gateway,
        parse the response telegram.

        Returns dict of VIF → value pairs.
        """
        if self.simulate:
            return None  # handled by _simulate

        try:
            sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            sock.settimeout(5)
            sock.connect((self.gateway_host, self.gateway_port))

            # SND_NKE (initialize slave) — short frame
            snd_nke = bytes([0x10, 0x40, address & 0xFF, (0x40 + address) & 0xFF, 0x16])
            sock.send(snd_nke)
            time.sleep(0.3)
            try:
                ack = sock.recv(1)  # expect 0xE5 ACK
            except socket.timeout:
                pass

            # REQ_UD2 (request data) — short frame
            req_ud2 = bytes([0x10, 0x7B, address & 0xFF, (0x7B + address) & 0xFF, 0x16])
            sock.send(req_ud2)
            time.sleep(0.5)

            # Read response (variable length telegram)
            data = b""
            while True:
                try:
                    chunk = sock.recv(256)
                    if not chunk:
                        break
                    data += chunk
                except socket.timeout:
                    break

            sock.close()

            if len(data) < 10:
                return None

            # Parse M-Bus telegram (simplified — production should use pyMeterBus)
            return self._parse_mbus_telegram(data)

        except Exception as e:
            log.warning(f"M-Bus request to address {address}: {e}")
            return None

    def _parse_mbus_telegram(self, data: bytes) -> dict:
        """
        Simplified M-Bus telegram parser.
        In production, use pyMeterBus or mbus-serial for full VIF/DIF decoding.
        """
        result = {}
        # This is a stub — real implementation needs full VIF table decoding
        # For now, just log that we got data
        log.debug(f"M-Bus response: {len(data)} bytes")
        return result

    def read_meter(self, device: MBusDevice) -> dict:
        """Read all fields from a meter."""
        if self.simulate:
            return self._simulate_meter(device)

        raw = self._mbus_request(device.address)
        if raw is None:
            device.online = False
            return {}

        device.online = True
        return raw

    def _simulate_meter(self, device: MBusDevice) -> dict:
        """Generate realistic utility meter values."""
        t = self._sim_tick
        phase = hash(device.entity_id) % 100
        wave = math.sin((t + phase) * 0.08)
        result = {}

        for f in device.fields:
            if f.vif == "volume":
                # Cumulative — always increasing
                base = 5000 + hash(device.entity_id) % 3000
                result[f.vif] = round(base + t * 0.02, 3)
            elif f.vif == "volume_flow":
                if device.meter_type == "water":
                    result[f.vif] = round(max(0, 12 + wave * 8), 2)  # L/min
                else:
                    result[f.vif] = round(max(0, 2.5 + wave * 1.5), 2)  # m3/h
            elif f.vif == "energy":
                base = 80000 + hash(device.entity_id) % 20000
                result[f.vif] = round(base + t * 0.1, 1)
            elif f.vif == "power":
                result[f.vif] = round(max(0, 25 + wave * 15), 1)
            elif f.vif == "flow_temperature":
                result[f.vif] = round(7 + wave * 1.5, 1)
            elif f.vif == "return_temperature":
                result[f.vif] = round(12 + wave * 1.5, 1)

        return result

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
            values = self.read_meter(device)
            device.online = len(values) > 0 or self.simulate
            device.last_poll_ts = time.time()

            for f in device.fields:
                val = values.get(f.vif)
                if val is None and self.simulate:
                    # Simulate mode handles values differently
                    val = values.get(f.vif)
                if val is not None:
                    f.last_value = val
                    f.last_read_ts = time.time()
                    total_reads += 1
                    if self.push_to_worldgraph(f.entity_id, f.property_key, val):
                        total_pushes += 1

        self._sim_tick += 1
        return total_reads, total_pushes

    def run(self):
        self._running = True
        log.info(f"M-Bus ingress started — polling every {self.poll_interval}s")
        if self.simulate:
            log.info("M-Bus driver running in SIMULATE mode")
        while self._running:
            try:
                reads, pushes = self.poll_once()
                log.debug(f"Poll: {reads} reads, {pushes} pushes")
            except Exception as e:
                log.error(f"Poll error: {e}")
            time.sleep(self.poll_interval)

    def stop(self):
        self._running = False

    def status(self) -> dict:
        return {
            "protocol": "mbus",
            "simulate": self.simulate,
            "gateway": f"{self.gateway_host}:{self.gateway_port}",
            "devices": [
                {"name": d.name, "address": d.address, "type": d.meter_type,
                 "online": d.online, "fields": len(d.fields)}
                for d in self.devices
            ],
        }


def main():
    parser = argparse.ArgumentParser(description="Surds M-Bus Ingress Driver")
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

    driver = MBusDriver(config, simulate=args.simulate)
    try:
        driver.run()
    except KeyboardInterrupt:
        driver.stop()


if __name__ == "__main__":
    main()
