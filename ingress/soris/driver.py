"""
Surds SORIS Ingress Driver
============================
Reads data from SORIS (Solar Radiation Information System) stations.

SORIS is typically deployed at research institutions and campuses
for monitoring solar irradiance and weather data, commonly used for:
  - Solar PV performance monitoring
  - HVAC load prediction (solar gain calculations)
  - Building energy modeling
  - Weather-normalized energy analysis

SORIS stations typically report via HTTP/REST endpoints or CSV files:
  - GHI (Global Horizontal Irradiance) — W/m²
  - DNI (Direct Normal Irradiance) — W/m²
  - DHI (Diffuse Horizontal Irradiance) — W/m²
  - Ambient temperature, wind speed, humidity
  - Solar panel cell temperature
  - UV index

Also supports generic weather station APIs (Davis, Campbell Scientific).

Dependencies: requests (pip install requests)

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

log = logging.getLogger("surds.soris")

# =============================================================================
# Data Point Mapping
# =============================================================================

@dataclass
class SORISField:
    """A SORIS data field -> WorldGraph property mapping."""
    field_name: str        # JSON key or CSV column in SORIS response
    entity_id: str
    property_key: str
    unit: str = ""
    transform: Optional[str] = None
    scale: float = 1.0
    last_value: Any = None
    last_read_ts: float = 0
    error_count: int = 0

@dataclass
class SORISStation:
    """A SORIS weather/solar radiation monitoring station."""
    url: str               # Base URL of SORIS API endpoint
    name: str
    entity_id: str
    schema: str
    parent: str
    station_id: str = ""   # Station identifier in multi-station setups
    api_key: str = ""      # Optional API key for authenticated endpoints
    data_format: str = "json"  # "json" or "csv"
    endpoint_path: str = "/api/latest"  # Path appended to base URL
    poll_interval: float = 30.0  # Weather data changes slowly
    fields: list[SORISField] = field(default_factory=list)
    online: bool = False
    last_poll_ts: float = 0


# =============================================================================
# SORIS Driver
# =============================================================================

class SORISDriver:
    """
    Polls SORIS solar radiation / weather stations via HTTP
    and pushes to WorldGraph.
    """

    def __init__(self, config: dict, simulate: bool = False):
        self.api_url = config["site"]["surds_api"]
        self.default_poll = config["site"].get("poll_interval_s", 5)
        self.simulate = simulate
        self.transforms = config.get("transforms", {})
        self.stations: list[SORISStation] = []
        self._running = False
        self._sim_tick = 0
        self._sim_start = time.time()

        soris_cfg = config.get("soris", {})
        for stn_cfg in soris_cfg.get("stations", []):
            station = SORISStation(
                url=stn_cfg["url"],
                name=stn_cfg["name"],
                entity_id=stn_cfg["entity_id"],
                schema=stn_cfg.get("schema", "weather_station"),
                parent=stn_cfg.get("parent", ""),
                station_id=stn_cfg.get("station_id", ""),
                api_key=stn_cfg.get("api_key", ""),
                data_format=stn_cfg.get("data_format", "json"),
                endpoint_path=stn_cfg.get("endpoint_path", "/api/latest"),
                poll_interval=stn_cfg.get("poll_interval_s",
                                          soris_cfg.get("poll_interval_s", 30)),
            )
            for fld_cfg in stn_cfg.get("fields", []):
                mapping = fld_cfg["map_to"]
                fld = SORISField(
                    field_name=fld_cfg["field"],
                    entity_id=fld_cfg.get("entity_id", stn_cfg["entity_id"]),
                    property_key=mapping["key"],
                    unit=mapping.get("unit", ""),
                    transform=mapping.get("transform"),
                    scale=fld_cfg.get("scale", 1.0),
                )
                station.fields.append(fld)
            self.stations.append(station)

        log.info(f"SORIS driver configured: {len(self.stations)} stations, "
                 f"{sum(len(s.fields) for s in self.stations)} fields")

    def poll_station(self, station: SORISStation):
        """Fetch latest data from a SORIS station."""
        if self.simulate:
            self._simulate_station(station)
            return

        try:
            url = station.url.rstrip("/") + station.endpoint_path
            headers = {}
            params = {}
            if station.api_key:
                headers["Authorization"] = f"Bearer {station.api_key}"
            if station.station_id:
                params["station"] = station.station_id

            resp = requests.get(url, headers=headers, params=params, timeout=10)
            resp.raise_for_status()

            if station.data_format == "json":
                data = resp.json()
                # Handle nested data — look for data at top level or under "data" key
                if isinstance(data, dict) and "data" in data:
                    data = data["data"]
                # If it's a list, take latest
                if isinstance(data, list) and data:
                    data = data[-1]

                for fld in station.fields:
                    value = data.get(fld.field_name)
                    if value is not None:
                        try:
                            value = float(value) * fld.scale
                        except (ValueError, TypeError):
                            pass
                        value = self.apply_transform(value, fld.transform)
                        fld.last_value = value
                        fld.last_read_ts = time.time()
                        fld.error_count = 0
                        self.push_to_worldgraph(fld.entity_id, fld.property_key, value)

            elif station.data_format == "csv":
                lines = resp.text.strip().split("\n")
                if len(lines) >= 2:
                    headers_row = [h.strip() for h in lines[0].split(",")]
                    values_row = [v.strip() for v in lines[-1].split(",")]
                    row_dict = dict(zip(headers_row, values_row))
                    for fld in station.fields:
                        raw = row_dict.get(fld.field_name)
                        if raw is not None:
                            try:
                                value = float(raw) * fld.scale
                            except ValueError:
                                value = raw
                            value = self.apply_transform(value, fld.transform)
                            fld.last_value = value
                            fld.last_read_ts = time.time()
                            self.push_to_worldgraph(fld.entity_id, fld.property_key, value)

            station.online = True

        except requests.exceptions.ConnectionError:
            log.warning(f"SORIS station unreachable: {station.name} at {station.url}")
            station.online = False
        except Exception as e:
            log.error(f"SORIS poll error [{station.name}]: {e}")
            station.online = False

        station.last_poll_ts = time.time()

    def _simulate_station(self, station: SORISStation):
        """Generate realistic solar/weather values for simulation."""
        t = self._sim_tick
        station.online = True

        # Simulate solar day cycle (6h sunrise -> 18h sunset)
        elapsed_s = time.time() - self._sim_start
        hour_of_day = (elapsed_s / 60) % 24  # Sped up: 1 min = 1 hour
        # Solar elevation approximation
        solar_elev = math.sin((hour_of_day - 6) / 12 * math.pi) if 6 <= hour_of_day <= 18 else 0
        solar_elev = max(0, solar_elev)

        cloud_factor = 0.7 + 0.3 * math.sin(t * 0.05)  # Slowly varying clouds
        noise = math.sin(t * 1.3) * 0.03

        for fld in station.fields:
            key = fld.property_key

            if "ghi" in key:
                # Global Horizontal Irradiance: 0-1100 W/m²
                value = round(1050 * solar_elev * cloud_factor + noise * 30, 1)
            elif "dni" in key:
                # Direct Normal Irradiance
                value = round(900 * solar_elev * cloud_factor * 0.85 + noise * 20, 1)
            elif "dhi" in key:
                # Diffuse Horizontal Irradiance
                value = round(150 * solar_elev * (1 - cloud_factor * 0.5) + noise * 10, 1)
            elif "uv" in key:
                value = round(max(0, 11 * solar_elev * cloud_factor), 1)
            elif "ambient_temp" in key or "air_temp" in key:
                # Diurnal temperature cycle
                base = 28 + 8 * math.sin((hour_of_day - 14) / 24 * 2 * math.pi)
                value = round(base + noise * 3, 1)
            elif "cell_temp" in key or "panel_temp" in key:
                # PV cell temp = ambient + irradiance contribution
                base = 30 + 8 * math.sin((hour_of_day - 14) / 24 * 2 * math.pi)
                value = round(base + 25 * solar_elev + noise * 2, 1)
            elif "humidity" in key:
                base = 60 - 15 * math.sin((hour_of_day - 14) / 24 * 2 * math.pi)
                value = round(max(20, min(95, base + noise * 10)), 0)
            elif "wind_speed" in key:
                value = round(max(0, 3 + 2 * math.sin(t * 0.07) + noise * 2), 1)
            elif "wind_dir" in key:
                value = round((180 + 90 * math.sin(t * 0.03)) % 360, 0)
            elif "pressure" in key or "barometric" in key:
                value = round(1013.25 + math.sin(t * 0.01) * 3, 1)
            elif "rain" in key or "precip" in key:
                value = round(max(0, math.sin(t * 0.08) - 0.7) * 5, 1)
            elif "solar_energy" in key or "insolation" in key:
                # Cumulative kWh/m²
                value = round(max(0, t * 0.003 * solar_elev), 2)
            elif "pv_power" in key:
                # PV array output
                value = round(max(0, 50 * solar_elev * cloud_factor), 1)
            elif "pv_energy" in key:
                value = round(max(0, t * 0.005 * solar_elev), 2)
            else:
                value = round(50 + math.sin(t * 0.1) * 20, 1)

            value = max(0, value) if isinstance(value, (int, float)) else value
            fld.last_value = value
            fld.last_read_ts = time.time()
            self.push_to_worldgraph(fld.entity_id, fld.property_key, value)

        station.last_poll_ts = time.time()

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
        log.info(f"SORIS driver entering poll loop ({len(self.stations)} stations)")

        if self.simulate:
            log.info("SORIS driver running in SIMULATE mode")
            for s in self.stations:
                s.online = True

        while self._running:
            now = time.time()
            for station in self.stations:
                if now - station.last_poll_ts >= station.poll_interval:
                    self.poll_station(station)

            self._sim_tick += 1
            time.sleep(1.0)  # Weather data doesn't change as fast

        log.info("SORIS driver stopped")

    def stop(self):
        self._running = False

    def status(self) -> dict:
        return {
            "protocol": "soris",
            "simulate": self.simulate,
            "stations": len(self.stations),
            "online": sum(1 for s in self.stations if s.online),
            "fields": sum(len(s.fields) for s in self.stations),
            "station_list": [
                {
                    "name": s.name,
                    "url": s.url,
                    "online": s.online,
                    "fields": len(s.fields),
                    "last_poll": s.last_poll_ts,
                }
                for s in self.stations
            ],
        }


# =============================================================================
# CLI
# =============================================================================

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Surds SORIS Ingress Driver")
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

    driver = SORISDriver(config, simulate=args.simulate)
    try:
        driver.run()
    except KeyboardInterrupt:
        driver.stop()
