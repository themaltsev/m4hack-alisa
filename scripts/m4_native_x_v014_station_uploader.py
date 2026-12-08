#!/usr/bin/env python3
"""Reconnectable, incremental pull of the station-local bounded telemetry ring."""
from __future__ import annotations

import argparse
import fcntl
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time
from datetime import datetime, timezone

STATION_MAC = "3c:0b:4f:ae:cf:86"
FALLBACK_IP = "192.168.10.245"
KEY = "/home/user/Documents/vps"
BASE = "/tmp/m4native-diag-v014"
ROOT = Path("/home/user/.local/state/alisa-voice/native/monitoring")
LOG = ROOT / "m4-native-x-v0.1.4-station-local.jsonl"
STATE = ROOT / "m4-native-x-v0.1.4-station-uploader.json"
PIDFILE = ROOT / "m4-native-x-v0.1.4-station-uploader.pid"
ROTATE_BYTES = 16 * 1024 * 1024
ROTATIONS = 3


def now_utc() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def write_row(row: dict) -> None:
    ROOT.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(ROOT, 0o700)
    fd = os.open(LOG, os.O_CREAT | os.O_APPEND | os.O_WRONLY, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        line = (json.dumps(row, ensure_ascii=True, separators=(",", ":")) + "\n").encode()
        size = os.fstat(fd).st_size
        if size + len(line) >= ROTATE_BYTES:
            os.close(fd)
            fd = -1
            old = LOG.with_name(LOG.name + f".{ROTATIONS}")
            old.unlink(missing_ok=True)
            for n in range(ROTATIONS - 1, 0, -1):
                src = LOG.with_name(LOG.name + f".{n}")
                if src.exists():
                    os.replace(src, LOG.with_name(LOG.name + f".{n+1}"))
            if LOG.exists():
                os.replace(LOG, LOG.with_name(LOG.name + ".1"))
            fd = os.open(LOG, os.O_CREAT | os.O_APPEND | os.O_WRONLY, 0o600)
            fcntl.flock(fd, fcntl.LOCK_EX)
        os.write(fd, line)
    finally:
        if fd >= 0:
            fcntl.flock(fd, fcntl.LOCK_UN)
            os.close(fd)


def load_state() -> dict:
    try:
        value = json.loads(STATE.read_text())
        if isinstance(value, dict):
            return value
    except (OSError, ValueError):
        pass
    return {"run_id": "", "last_seq": 0}


def save_state(value: dict) -> None:
    ROOT.mkdir(mode=0o700, parents=True, exist_ok=True)
    tmp = STATE.with_suffix(".tmp")
    tmp.write_text(json.dumps(value, separators=(",", ":")))
    os.chmod(tmp, 0o600)
    os.replace(tmp, STATE)


def discover_ip() -> str:
    try:
        r = subprocess.run(["ip", "neigh"], capture_output=True, text=True, timeout=2)
        for line in r.stdout.splitlines():
            fields = line.split()
            if STATION_MAC not in line.lower() or not fields:
                continue
            ip = fields[0]
            if re.fullmatch(r"(?:\d{1,3}\.){3}\d{1,3}", ip):
                return ip
    except (OSError, subprocess.TimeoutExpired):
        pass
    return FALLBACK_IP


def fetch(ip: str, after: int, timeout: int) -> tuple[str, list[str]]:
    remote = (
        f"BASE={BASE}; "
        "printf '@@RUN\\t'; cat \"$BASE/run_id\" 2>/dev/null || echo unknown; "
        "for f in \"$BASE/metrics.jsonl.3\" \"$BASE/metrics.jsonl.2\" "
        "\"$BASE/metrics.jsonl.1\" \"$BASE/metrics.jsonl\"; do "
        "[ -f \"$f\" ] || continue; "
        f"busybox awk -F'\"seq\":' -v after={after} "
        "'NF>1 {s=$2; sub(/[^0-9].*/,\"\",s); if ((s+0)>after) print}' \"$f\"; "
        "done"
    )
    cmd = [
        "ssh", "-F", "/dev/null", "-i", KEY,
        "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=yes", "-o", "HostKeyAlias=" + FALLBACK_IP,
        "-o", "ConnectTimeout=5", "-o", "ServerAliveInterval=5",
        "-o", "ServerAliveCountMax=1", "root@" + ip, remote,
    ]
    result = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if result.returncode:
        raise RuntimeError("ssh_failed")
    run_id = ""
    rows = []
    for line in result.stdout.splitlines():
        if line.startswith("@@RUN\t"):
            run_id = line.split("\t", 1)[1].strip()
        elif line.startswith("{"):
            rows.append(line)
    if not run_id:
        raise RuntimeError("collector_unavailable")
    return run_id, rows


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interval", type=float, default=5.0)
    parser.add_argument("--timeout", type=int, default=12)
    parser.add_argument("--once", action="store_true")
    parser.add_argument("--station-ip", default="auto")
    args = parser.parse_args()
    if not 2 <= args.interval <= 60:
        parser.error("--interval must be 2..60 seconds")
    if not 6 <= args.timeout <= 60:
        parser.error("--timeout must be 6..60 seconds")

    ROOT.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(ROOT, 0o700)
    pid_fd = os.open(PIDFILE, os.O_CREAT | os.O_RDWR, 0o600)
    try:
        fcntl.flock(pid_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(pid_fd)
        return 0
    os.ftruncate(pid_fd, 0)
    os.write(pid_fd, f"{os.getpid()}\n".encode())
    os.fsync(pid_fd)
    state = load_state()
    failures = 0
    last_error_log = 0.0
    stop = False

    def request_stop(_sig, _frame):
        nonlocal stop
        stop = True

    old_term = signal.signal(signal.SIGTERM, request_stop)
    old_int = signal.signal(signal.SIGINT, request_stop)
    try:
        while not stop:
            ip = discover_ip() if args.station_ip == "auto" else args.station_ip
            after = int(state.get("last_seq", 0))
            try:
                run_id, raw_rows = fetch(ip, after, args.timeout)
                if run_id != state.get("run_id"):
                    write_row({"kind": "source_run_changed", "utc_received": now_utc(),
                               "run_id": run_id, "previous_run_id": state.get("run_id", "")})
                    state = {"run_id": run_id, "last_seq": 0}
                rows = []
                for raw in raw_rows:
                    try:
                        row = json.loads(raw)
                    except ValueError:
                        continue
                    if not isinstance(row, dict) or row.get("run_id") != run_id:
                        continue
                    seq = row.get("seq")
                    if type(seq) is not int or seq <= int(state.get("last_seq", 0)):
                        continue
                    rows.append(row)
                rows.sort(key=lambda r: r["seq"])
                last = int(state.get("last_seq", 0))
                for row in rows:
                    seq = row["seq"]
                    if seq > last + 1:
                        write_row({"kind": "upload_gap", "utc_received": now_utc(),
                                   "run_id": run_id, "missing_from_seq": last + 1,
                                   "missing_to_seq": seq - 1, "missing_count": seq - last - 1})
                    row["uploaded_utc"] = now_utc()
                    write_row(row)
                    last = seq
                state.update({"run_id": run_id, "last_seq": last, "station_ip": ip,
                              "last_success_utc": now_utc()})
                save_state(state)
                failures = 0
            except subprocess.TimeoutExpired:
                failures += 1
                if time.monotonic() - last_error_log >= 60 or failures == 1:
                    write_row({"kind": "upload_error", "utc_received": now_utc(),
                               "reason": "ssh_timeout", "consecutive_failures": failures})
                    last_error_log = time.monotonic()
            except (OSError, RuntimeError, ValueError):
                failures += 1
                if time.monotonic() - last_error_log >= 60 or failures == 1:
                    write_row({"kind": "upload_error", "utc_received": now_utc(),
                               "reason": "ssh_or_export_failed",
                               "consecutive_failures": failures})
                    last_error_log = time.monotonic()
            if args.once:
                break
            deadline = time.monotonic() + args.interval
            while not stop and time.monotonic() < deadline:
                time.sleep(min(0.25, deadline - time.monotonic()))
    finally:
        signal.signal(signal.SIGTERM, old_term)
        signal.signal(signal.SIGINT, old_int)
        os.ftruncate(pid_fd, 0)
        os.fsync(pid_fd)
        os.close(pid_fd)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
