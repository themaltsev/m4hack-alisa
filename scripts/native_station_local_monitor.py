#!/usr/bin/env python3
"""Sample Native status and Mini 2 mute GPIO locally, then persist an allowlist.

One SSH tunnel feeds a shell loop running ON THE STATION. Each iteration reads
the physical GPIO and invokes the read-only Native `status <state-dir>` action.
Raw status is parsed in memory and never written; only sanitize_status output is
persisted on the workstation. No audio, transcript, IDs, credentials, or raw
logs are recorded. The monitor never writes to the station or changes MUTE.
"""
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

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from alisa_native_telemetry import sanitize_status  # noqa: E402

BASTION = "root@192.168.10.29"
KEY = Path("/home/user/Documents/vps")
DEFAULT_BASELINE = Path(
    "/home/user/.local/state/alisa-voice/native/diagnostics/"
    "mute-repro-last-call-20261207.json"
)
DEFAULT_OUTPUT_DIR = Path(
    "/home/user/.local/state/alisa-voice/native/diagnostics"
)

REMOTE_LOOP = r'''umask 077
BIN=/data/opt/alisa-standalone/bin/alisa-standalone
STATE=/data/opt/alisa-standalone/state
while :; do
    IFS= read -r uptime < /proc/uptime || exit 2
    IFS= read -r gpio < /sys/class/gpio/gpio414/value 2>/dev/null || gpio=unknown
    case "$gpio" in 0|1) ;; *) gpio=unknown ;; esac
    printf '@@SAMPLE\t%s\t%s\n' "$uptime" "$gpio"
    "$BIN" status "$STATE" 2>/dev/null
    rc=$?
    IFS= read -r end_uptime < /proc/uptime || end_uptime="$uptime"
    printf '@@END\t%s\t%s\n' "$end_uptime" "$rc"
    sleep INTERVAL
done
'''


def now_utc() -> str:
    return datetime.now(timezone.utc).isoformat()


def audio_view(status: dict) -> dict:
    return status.get("audio") or status.get("last_call") or {}


def nested_pcm(status: dict) -> dict:
    audio = audio_view(status)
    return audio.get("pcm_metrics", {}) if isinstance(audio, dict) else {}


def event_delta(before: dict, current: dict) -> dict:
    return {
        key: value - before.get(key, 0) if value >= before.get(key, 0) else value
        for key, value in current.items()
        if type(value) is int and value >= 0
        and (value != before.get(key, 0))
    }


def write_row(handle, row: dict) -> None:
    fcntl.flock(handle.fileno(), fcntl.LOCK_EX)
    handle.write(json.dumps(row, ensure_ascii=False, separators=(",", ":")) + "\n")
    handle.flush()
    fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interval", type=float, default=0.15,
                        help="station-side delay, 0.10–0.20 s (default 0.15)")
    parser.add_argument("--duration", type=float, default=1200,
                        help="maximum run time in seconds; default 1200 (20 min)")
    parser.add_argument("--key", type=Path, default=KEY)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--mark", help="append a bounded A/B scenario marker to an existing log")
    args = parser.parse_args(argv)
    if args.mark is not None:
        if not re.fullmatch(r"[AB][1-3]-(start|noresponse|silence-start|repeat|mute-on|mute-off|end)", args.mark):
            parser.error("marker must match A1-start, A1-repeat, B1-mute-on, etc.")
        if not args.output or not args.output.is_file():
            parser.error("--mark requires --output pointing to an existing monitor log")
        with args.output.open("a", encoding="utf-8") as marker_file:
            os.chmod(args.output, 0o600)
            write_row(marker_file, {"schema": 1, "kind": "annotation", "marker": args.mark,
                                    "host_utc": now_utc()})
        print(f"Recorded marker {args.mark} in {args.output}")
        return 0
    if not 0.10 <= args.interval <= 0.20:
        parser.error("--interval must be between 0.10 and 0.20 seconds")
    if not 60 <= args.duration <= 3600:
        parser.error("--duration must be between 60 and 3600 seconds")
    if not args.key.is_file():
        parser.error("SSH key file is unavailable")
    if not args.baseline.is_file():
        parser.error("calls=21 baseline is missing")

    baseline = json.loads(args.baseline.read_text(encoding="utf-8"))
    baseline_status = baseline.get("status", {})
    baseline_calls = baseline_status.get("calls")
    baseline_call = baseline_status.get("last_call", {})
    if baseline_calls != 21:
        parser.error("baseline is not the expected calls=21 checkpoint")

    DEFAULT_OUTPUT_DIR.mkdir(parents=True, exist_ok=True, mode=0o700)
    os.chmod(DEFAULT_OUTPUT_DIR, 0o700)
    output = args.output or DEFAULT_OUTPUT_DIR / (
        "mute-ab-local-" + datetime.now().strftime("%Y%m%dT%H%M%S%z") + ".jsonl"
    )
    output.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    fd = os.open(output, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_APPEND, 0o600)

    station_script = REMOTE_LOOP.replace("INTERVAL", f"{args.interval:.2f}")
    station_command = (
        "ssh -o BatchMode=yes -o StrictHostKeyChecking=yes "
        "-o ConnectTimeout=8 alisa 'sh -s'"
    )
    command = [
        "ssh", "-F", "/dev/null", "-i", str(args.key),
        "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=yes", "-o", "ConnectTimeout=8",
        "-p", "22", BASTION, station_command,
    ]
    env = {**os.environ, "LC_ALL": "C"}
    proc = subprocess.Popen(
        command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL, text=True, encoding="utf-8", errors="replace",
        bufsize=1, start_new_session=True, env=env,
    )
    assert proc.stdin is not None and proc.stdout is not None
    proc.stdin.write(station_script)
    proc.stdin.close()

    previous_markers = None
    previous_events: dict[str, int] = {}
    previous_counters: dict[str, int] = {}
    calls = baseline_calls
    call_started_uptime = None
    first_voice_audio_seen = False
    sequence = 0
    frame_uptime = None
    frame_gpio = "unknown"
    status_lines: list[str] = []
    started = time.monotonic()
    interrupted = False

    def interrupt(_signum, _frame):
        nonlocal interrupted
        interrupted = True

    old_int = signal.signal(signal.SIGINT, interrupt)
    old_term = signal.signal(signal.SIGTERM, interrupt)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as out:
            header = {
                "schema": 1,
                "kind": "header",
                "started_utc": now_utc(),
                "source": "station_local_status_and_gpio",
                "interval_target_ms": round(args.interval * 1000),
                "baseline_calls": baseline_calls,
                "baseline_last_call": sanitize_status({"last_call": baseline_call}).get("last_call", {}),
                "baseline_path": str(args.baseline),
                "station_state_path": "/data/opt/alisa-standalone/state",
                "notes": [
                    "Station uptime brackets every local status read; UTC is host receipt time.",
                    "Raw station JSON is sanitized in memory and never persisted.",
                    "GPIO 0=muted, 1=unmuted per observed Mini 2 gpio-414 polarity.",
                ],
            }
            write_row(out, header)
            print(f"Monitoring station locally; output: {output}", flush=True)
            print("Start A/B repeats when ready. Ctrl-C ends the monitor safely.", flush=True)

            for line in proc.stdout:
                if interrupted or time.monotonic() - started >= args.duration:
                    break
                line = line.rstrip("\r\n")
                if line.startswith("@@SAMPLE\t"):
                    fields = line.split("\t", 2)
                    frame_uptime = float(fields[1].split()[0])
                    frame_gpio = fields[2] if len(fields) > 2 else "unknown"
                    status_lines = []
                    continue
                if line.startswith("@@END\t"):
                    fields = line.split("\t", 2)
                    end_uptime = float(fields[1].split()[0])
                    rc = int(fields[2]) if len(fields) > 2 else -1
                    sequence += 1
                    try:
                        raw = json.loads("\n".join(status_lines))
                        safe = sanitize_status(raw)
                    except (ValueError, TypeError):
                        safe = {"phase": "unknown", "error": "status_parse_failed"}

                    active = audio_view(safe)
                    native = safe.get("native", {})
                    events = active.get("event_types", {}) if isinstance(active, dict) else {}
                    deltas = event_delta(previous_events, events)
                    counters = {
                        key: active[key] for key in (
                            "microphone_frames", "microphone_nonzero", "microphone_read_errors",
                            "muted_frames", "sent", "received", "audible_blocks",
                            "rendered_blocks", "uplink_rejected",
                        ) if isinstance(active, dict) and type(active.get(key)) is int
                    }
                    counter_deltas = event_delta(previous_counters, counters)
                    current_calls = safe.get("calls", calls)
                    if current_calls != calls:
                        calls = current_calls
                        call_started_uptime = frame_uptime
                        first_voice_audio_seen = False
                        previous_events = {}
                        previous_counters = {}
                        deltas = events
                        counter_deltas = counters

                    phase = safe.get("phase")
                    if phase in {"connecting", "active"} and call_started_uptime is None:
                        call_started_uptime = frame_uptime
                    voice_audio_delta = (
                        deltas.get("response.audio.delta", 0) > 0
                        or counter_deltas.get("audible_blocks", 0) > 0
                        or counter_deltas.get("rendered_blocks", 0) > 0
                    )
                    inbound_audio_delta = counter_deltas.get("received", 0) > 0
                    first_voice_audio = bool(voice_audio_delta and not first_voice_audio_seen)
                    first_voice_audio_seen = first_voice_audio_seen or voice_audio_delta
                    markers = {
                        "phase": phase,
                        "native_mode": native.get("mode"),
                        "native_state": native.get("native_state"),
                        "focus_ready": native.get("focus_ready"),
                        "server_state": safe.get("last_server_state") or active.get("last_server_state"),
                        "microphone_bound": active.get("microphone_bound"),
                        "channel_open": active.get("channel_open"),
                    }
                    state_change = {
                        key: value for key, value in markers.items()
                        if previous_markers is None or previous_markers.get(key) != value
                    }
                    row = {
                        "schema": 1,
                        "kind": "sample",
                        "sequence": sequence,
                        "host_utc_received": now_utc(),
                        "station_uptime_begin_s": frame_uptime,
                        "station_uptime_end_s": end_uptime,
                        "local_read_elapsed_ms": round((end_uptime - frame_uptime) * 1000, 1),
                        "status_exit_code": rc,
                        "calls": calls,
                        "gpio414_value": frame_gpio,
                        "status": safe,
                        "event_deltas": deltas,
                        "counter_deltas": counter_deltas,
                        "state_changes": state_change,
                        "first_inbound_audio_packet_observed": inbound_audio_delta,
                        "first_voice_audio_observed": first_voice_audio,
                        "since_call_start_ms": (
                            round((frame_uptime - call_started_uptime) * 1000, 1)
                            if call_started_uptime is not None else None
                        ),
                        "pcm_metrics_if_exported": nested_pcm(safe),
                    }
                    write_row(out, row)
                    previous_markers = markers
                    previous_events = events
                    previous_counters = counters
                    continue
                if frame_uptime is not None:
                    status_lines.append(line)

            write_row(out, {"schema": 1, "kind": "footer", "ended_utc": now_utc(),
                            "samples": sequence, "interrupted": interrupted})
    finally:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=3)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
        signal.signal(signal.SIGINT, old_int)
        signal.signal(signal.SIGTERM, old_term)

    print(f"Saved {sequence} samples to {output}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
