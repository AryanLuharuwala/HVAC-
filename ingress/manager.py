"""
Surds Ingress Manager
======================
Orchestrates all protocol drivers (BACnet, Modbus, IEC 61850, M-Bus),
runs them in threads, provides unified status/health monitoring,
and handles reconnection.

Usage:
  python manager.py --config config/site.yaml
  python manager.py --config config/site.yaml --simulate
  python manager.py --config config/site.yaml --protocols bacnet,modbus
"""

import argparse
import logging
import signal
import sys
import threading
import time
from pathlib import Path
from typing import Any, Optional

import yaml

# Import protocol drivers
from bacnet.driver import BACnetDriver
from modbus.driver import ModbusDriver
from iec61850.driver import IEC61850Driver
from mbus.driver import MBusDriver
from opcua.driver import OPCUADriver
from snmp.driver import SNMPDriver
from soris.driver import SORISDriver

log = logging.getLogger("surds.ingress")

# ═══════════════════════════════════════════════════════════════════════════════
# Ingress Manager
# ═══════════════════════════════════════════════════════════════════════════════

class DriverThread:
    """Wraps a protocol driver in a managed thread with health monitoring."""

    def __init__(self, name: str, driver: Any):
        self.name = name
        self.driver = driver
        self.thread: Optional[threading.Thread] = None
        self.started_at: float = 0
        self.restart_count: int = 0
        self.last_error: Optional[str] = None
        self.max_restarts: int = 5
        self.restart_delay: float = 5.0

    def start(self):
        self.thread = threading.Thread(
            target=self._run_with_restart,
            name=f"ingress-{self.name}",
            daemon=True,
        )
        self.started_at = time.time()
        self.thread.start()
        log.info(f"Started {self.name} driver thread")

    def _run_with_restart(self):
        while self.restart_count < self.max_restarts:
            try:
                self.driver.run()
                break  # clean exit
            except Exception as e:
                self.restart_count += 1
                self.last_error = str(e)
                log.error(f"{self.name} driver crashed ({self.restart_count}/{self.max_restarts}): {e}")
                if self.restart_count < self.max_restarts:
                    log.info(f"Restarting {self.name} in {self.restart_delay}s...")
                    time.sleep(self.restart_delay)
                    self.restart_delay = min(self.restart_delay * 2, 60)  # exponential backoff
                else:
                    log.error(f"{self.name} exceeded max restarts — giving up")

    def stop(self):
        if hasattr(self.driver, 'stop'):
            self.driver.stop()
        if self.thread and self.thread.is_alive():
            self.thread.join(timeout=5)

    @property
    def alive(self) -> bool:
        return self.thread is not None and self.thread.is_alive()

    def status(self) -> dict:
        driver_status = {}
        if hasattr(self.driver, 'status'):
            driver_status = self.driver.status()
        return {
            "name": self.name,
            "alive": self.alive,
            "uptime_s": round(time.time() - self.started_at, 1) if self.started_at else 0,
            "restart_count": self.restart_count,
            "last_error": self.last_error,
            **driver_status,
        }


class IngressManager:
    """
    Central orchestrator for all ingress protocol drivers.

    Starts each protocol in its own thread, monitors health,
    and provides a unified status endpoint.
    """

    DRIVER_CLASSES = {
        "bacnet": BACnetDriver,
        "modbus": ModbusDriver,
        "iec61850": IEC61850Driver,
        "mbus": MBusDriver,
        "opcua": OPCUADriver,
        "snmp": SNMPDriver,
        "soris": SORISDriver,
    }

    def __init__(self, config: dict, simulate: bool = False, protocols: Optional[list] = None):
        self.config = config
        self.simulate = simulate
        self.drivers: list[DriverThread] = []
        self._running = False

        # Determine which protocols to run
        available = set(self.DRIVER_CLASSES.keys())
        if protocols:
            requested = set(protocols)
            active = available & requested
            skipped = requested - available
            if skipped:
                log.warning(f"Unknown protocols: {skipped}")
        else:
            # Auto-detect from config
            active = set()
            for proto in available:
                if proto in config:
                    section = config[proto]
                    if (section.get("devices") or section.get("servers")
                            or section.get("stations")):
                        active.add(proto)

        # Instantiate drivers
        for proto in sorted(active):
            try:
                driver_cls = self.DRIVER_CLASSES[proto]
                driver = driver_cls(config, simulate=simulate)
                self.drivers.append(DriverThread(proto, driver))
                log.info(f"Initialized {proto} driver")
            except Exception as e:
                log.error(f"Failed to initialize {proto} driver: {e}")

        if not self.drivers:
            log.warning("No protocol drivers initialized — check config")

    def start(self):
        """Start all driver threads."""
        self._running = True
        log.info(f"Ingress manager starting {len(self.drivers)} protocol drivers")
        for dt in self.drivers:
            dt.start()

    def stop(self):
        """Stop all driver threads."""
        log.info("Ingress manager shutting down...")
        self._running = False
        for dt in self.drivers:
            dt.stop()
        log.info("All drivers stopped")

    def run(self):
        """Start drivers and block until interrupted."""
        self.start()
        try:
            while self._running:
                time.sleep(1)
                # Health check — log dead threads
                for dt in self.drivers:
                    if not dt.alive and dt.restart_count >= dt.max_restarts:
                        log.error(f"{dt.name} driver is dead (exhausted restarts)")
        except KeyboardInterrupt:
            pass
        finally:
            self.stop()

    def status(self) -> dict:
        """Unified status across all protocols."""
        return {
            "ingress_manager": {
                "running": self._running,
                "simulate": self.simulate,
                "protocols": len(self.drivers),
            },
            "drivers": [dt.status() for dt in self.drivers],
        }


# ═══════════════════════════════════════════════════════════════════════════════
# Status Server (optional — lightweight Flask/HTTP for monitoring)
# ═══════════════════════════════════════════════════════════════════════════════

def run_status_server(manager: IngressManager, port: int = 8089):
    """Optional HTTP status endpoint for the ingress manager."""
    try:
        from http.server import HTTPServer, BaseHTTPRequestHandler
        import json

        class StatusHandler(BaseHTTPRequestHandler):
            def do_GET(self):
                if self.path == "/status" or self.path == "/":
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Access-Control-Allow-Origin", "*")
                    self.end_headers()
                    self.wfile.write(json.dumps(manager.status(), indent=2).encode())
                elif self.path == "/health":
                    alive = all(dt.alive for dt in manager.drivers)
                    self.send_response(200 if alive else 503)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(json.dumps({"healthy": alive}).encode())
                else:
                    self.send_response(404)
                    self.end_headers()

            def log_message(self, format, *args):
                pass  # suppress request logs

        server = HTTPServer(("0.0.0.0", port), StatusHandler)
        log.info(f"Ingress status server on http://0.0.0.0:{port}/status")
        server.serve_forever()
    except Exception as e:
        log.error(f"Status server failed: {e}")


# ═══════════════════════════════════════════════════════════════════════════════
# CLI
# ═══════════════════════════════════════════════════════════════════════════════

def main():
    parser = argparse.ArgumentParser(description="Surds Ingress Manager")
    parser.add_argument("--config", default="config/site.yaml",
                        help="Path to site configuration YAML")
    parser.add_argument("--simulate", action="store_true",
                        help="Run all drivers in simulate mode (no real hardware)")
    parser.add_argument("--protocols", type=str, default=None,
                        help="Comma-separated list of protocols to run (e.g. bacnet,modbus)")
    parser.add_argument("--status-port", type=int, default=8089,
                        help="Port for HTTP status endpoint (0 to disable)")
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

    protocols = args.protocols.split(",") if args.protocols else None
    manager = IngressManager(config, simulate=args.simulate, protocols=protocols)

    # Start status server in background thread
    if args.status_port > 0:
        status_thread = threading.Thread(
            target=run_status_server,
            args=(manager, args.status_port),
            daemon=True,
        )
        status_thread.start()

    # Handle SIGTERM gracefully
    def handle_signal(sig, frame):
        log.info(f"Received signal {sig}")
        manager.stop()
        sys.exit(0)

    signal.signal(signal.SIGTERM, handle_signal)

    manager.run()


if __name__ == "__main__":
    main()
