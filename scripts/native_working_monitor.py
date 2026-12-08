#!/usr/bin/env python3
"""Read-only interval monitor for a working Alisa Native session.

Writes only allowlisted status counters and state deltas. Never persists audio,
transcripts, WebRTC addresses, tokens, or arbitrary remote command output.
The Station is queried through the authorized Ubuntu24 SSH hop; no remote file
or service is changed.
"""
from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import math
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time
from datetime import datetime, timezone

BASTION = "root@192.168.10.29"
NATIVE_BIN = "/data/opt/alisa-standalone/bin/alisa-standalone"
CHECKPOINT_DEFAULT = Path.home() / ".local/state/alisa-voice/native/checkpoints/WORKING_NATIVE_1X.json"
OUTPUT_DEFAULT = Path.home() / ".local/state/alisa-voice/native/monitoring/WORKING_NATIVE_1X.jsonl"
MANIFEST = Path.home() / ".local/share/alisa-voice/package-manifest.json"

SAMPLE_SCRIPT = r'''set +e
printf 'CLOCK\t'; date '+%Y-%m-%dT%H:%M:%S%z %s'
printf 'UPTIME\t'; cat /proc/uptime
printf 'STATUS_BEGIN\n'; /data/opt/alisa-standalone/bin/alisa-standalone status; printf '\nSTATUS_END\n'
printf 'GAIN\t'; grep -E '^ALICE_CAPTURE_GAIN=' /data/opt/alisa-standalone/runtime.env 2>/dev/null || echo unset-default-1x
printf 'PROCESS\n'; hz=$(getconf CLK_TCK 2>/dev/null); [ -n "$hz" ] || hz=100; printf 'CLK_TCK\t%s\n' "$hz"
for d in /proc/[0-9]*; do
 p=${d#/proc/}; n=$(cat "$d/comm" 2>/dev/null) || continue
 case "$n" in maind|quasar*|alisa-standalon|socat|q|*keep*|*aux*)
  statline=$(sed 's/^.*) //' "$d/stat" 2>/dev/null); set -- $statline
  state=$1; ppid=$2; utime=$12; stime=$13; start=$20
  rss=$(sed -n 's/^VmRSS:[[:space:]]*\([0-9]*\).*/\1/p' "$d/status" 2>/dev/null | head -n 1)
  exe=$(readlink "$d/exe" 2>/dev/null)
  profile=$(tr '\000' ' ' < "$d/cmdline" 2>/dev/null | grep -oE 'launch[^ ]*\.json' | head -n 1)
  printf 'PROC\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$p" "$ppid" "$n" "$state" "$utime" "$stime" "$start" "$rss" "$exe${profile:+|$profile}"
  case "$n" in maind|alisa-standalon)
   for key in LD_PRELOAD ALICE_CAPTURE_SOCKET ALICE_CAPTURE_GAIN ALSA_CONFIG_PATH ALICE_QUASAR_CONFIG; do
    value=$(tr '\000' '\n' < "$d/environ" 2>/dev/null | sed -n "s/^$key=//p" | head -n 1)
    [ -n "$value" ] && printf 'ENV\t%s\t%s\t%s\n' "$p" "$key" "$value"
   done
   ;;
  esac
  ;;
 esac
done
printf 'MIXER\n'
if command -v amixer >/dev/null 2>&1; then
 printf 'MIX_HEADPHONE\t'; amixer -c 0 sget 'AUX Headphone' 2>/dev/null | sed -n 's/.*Mono: Playback //p' | head -n 1
 printf 'MIX_DAC\t'; amixer -c 0 sget 'AUX DAC' 2>/dev/null | sed -n 's/.*Mono: Playback //p' | head -n 1
else printf 'MIX_HEADPHONE\tunavailable\nMIX_DAC\tunavailable\n'; fi
printf 'ROUTE\n'
for f in /data/opt/alisa-standalone/tts-asound.conf /data/opt/alisa-standalone/quasar.speech.json; do
 [ -r "$f" ] || continue
 printf 'FILE\t%s\n' "$f"
 grep -oE 'pcm\.alice_native_tts|slave\.pcm "default"|alsasink[^"}]*|alice_native_tts' "$f" 2>/dev/null | head -n 8
done
printf 'SOCKET\n'; ls -ln /tmp/alisa-standalone/microphone.sock 2>/dev/null
printf 'ALSA\n'; cat /proc/asound/cards /proc/asound/pcm 2>/dev/null
for f in /proc/asound/card0/pcm*/sub*/status; do
 [ -r "$f" ] && { printf 'PCM\t%s\t' "$f"; grep -E 'state:|owner_pid|delay:' "$f" | tr '\n' ';'; printf '\n'; }
done
'''

BASELINE_SCRIPT = r'''set +e
printf 'VERSION\t'; cat /system/vendor/quasar/version_full 2>/dev/null; printf '\n'
for f in /system/vendor/quasar/quasar_launcher2 /system/vendor/quasar/maind /system/vendor/quasar/libs/libyandex_evil.so /data/opt/alisa-standalone/vqe_tap.so /data/opt/alisa-standalone/mute_gpio.so /data/opt/alisa-standalone/tts_gate.so /data/opt/alisa-standalone/bin/alisa-standalone; do
 [ -r "$f" ] && sha256sum "$f"
done
'''

PROCESS_NAMES = {"maind", "quasar_launcher", "quasar_launcher2", "alisa-standalon", "socat", "q"}
PROCESS_TICKS_PER_SECOND = 100.0  # fallback; sample-specific CLK_TCK is preferred.
NATIVE_KEYS = ("focus_ready", "native_state", "wake_blocks", "commands", "recognition_starts", "mode", "wire_format")
AUDIO_COUNTERS = ("microphone_frames", "microphone_nonzero", "microphone_read_errors", "muted_frames",
                  "uplink_rejected", "sent", "received", "audible_blocks", "open_cue_played",
                  "microphone_bound", "channel_open", "assistant_text_seen", "last_server_state",
                  "jitter_ms", "max_arrival_gap_ms", "alsa_underruns")
CONNECTION_KEYS = ("ice_state", "peer_state", "data_channel_open", "gathered")
PCM_FIELDS = ("samples", "frames", "rms", "peak", "clipped_samples", "near_silence_samples")
NETEQ_KEYS = ("packets", "discarded_packets", "insert_errors", "render_errors", "concealed_samples",
              "silent_concealed_samples", "concealment_events", "mean_delay_ms", "current_delay_ms",
              "target_delay_ms", "buffer_flushes", "interruption_count")
CONTINUITY_KEYS = ("datagrams", "samples", "bad_datagrams", "recv_gaps_over_25ms", "max_recv_gap_us")
RTP_KEYS = ("attempts", "accepted", "timestamp_step_errors", "send_gaps_over_25ms", "max_send_gap_us")


def manifest_version() -> str | None:
    try:
        value = json.loads(MANIFEST.read_text(encoding="utf-8"))
        version = value.get("version")
        return version if isinstance(version, str) else None
    except (OSError, ValueError):
        return None


def safe_status(raw: dict) -> dict:
    """Strict allowlist; status text/audio/SDP/ICE addresses never reach disk."""
    out = {}
    for key in ("phase", "open_source", "agent_connected", "calls"):
        value = raw.get(key)
        if key in ("phase", "open_source") and isinstance(value, str) and len(value) <= 64:
            out[key] = value
        elif key == "agent_connected" and type(value) is bool:
            out[key] = value
        elif key == "calls" and type(value) is int and value >= 0:
            out[key] = value
    native = raw.get("native")
    if isinstance(native, dict):
        out["native"] = {k: native[k] for k in NATIVE_KEYS if type(native.get(k)) in (bool, int, float, str)}
    audio = raw.get("audio")
    if isinstance(audio, dict):
        item = {}
        for key in AUDIO_COUNTERS:
            value = audio.get(key)
            if type(value) in (bool, int, float) or key == "last_server_state" and isinstance(value, str) and len(value) <= 64:
                item[key] = value
        conn = audio.get("connection")
        if isinstance(conn, dict):
            item["connection"] = {k: conn[k] for k in CONNECTION_KEYS if type(conn.get(k)) in (bool, int, float, str)}
        events = audio.get("event_types")
        if isinstance(events, dict):
            item["event_types"] = {k: v for k, v in events.items()
                                   if isinstance(k, str) and re.fullmatch(r"[a-zA-Z0-9_.-]{1,64}", k)
                                   and type(v) is int and v >= 0}
        metrics = audio.get("pcm_metrics")
        if isinstance(metrics, dict):
            live = metrics.get("live_vqe")
            if isinstance(live, dict):
                item["pcm_metrics"] = {"live_vqe": {}}
                for channel in ("vqe_output", "opus_input", "opus_local_decode"):
                    metric = live.get(channel)
                    if isinstance(metric, dict):
                        item["pcm_metrics"]["live_vqe"][channel] = {
                            k: metric[k] for k in PCM_FIELDS if type(metric.get(k)) in (int, float) and metric[k] >= 0
                        }
            neteq_pcm = metrics.get("neteq_output")
            if isinstance(neteq_pcm, dict):
                item.setdefault("pcm_metrics", {})["neteq_output"] = {
                    k: neteq_pcm[k] for k in PCM_FIELDS if type(neteq_pcm.get(k)) in (int, float) and neteq_pcm[k] >= 0
                }
        for key, allowed in (("neteq", NETEQ_KEYS), ("microphone_continuity", CONTINUITY_KEYS), ("outbound_rtp", RTP_KEYS)):
            value = audio.get(key)
            if isinstance(value, dict):
                item[key] = {k: value[k] for k in allowed if type(value.get(k)) in (int, float) and value[k] >= 0}
        out["audio"] = item
    return out


def parse_tsv(raw: str) -> dict:
    result = {"processes": {}, "env": {}, "mixer": {}, "route": [], "pcm": [], "socket": [], "clock": None, "uptime": None, "clk_tck": 100.0}
    in_process = in_mixer = in_route = in_pcm = in_socket = False
    for line in raw.splitlines():
        if line.startswith("STATUS_BEGIN") or line.startswith("STATUS_END"):
            continue
        if line == "PROCESS": in_process, in_mixer, in_route, in_pcm, in_socket = True, False, False, False, False; continue
        if line == "MIXER": in_process, in_mixer, in_route, in_pcm, in_socket = False, True, False, False, False; continue
        if line == "ROUTE": in_process, in_mixer, in_route, in_pcm, in_socket = False, False, True, False, False; continue
        if line == "SOCKET": in_process, in_mixer, in_route, in_pcm, in_socket = False, False, False, False, True; continue
        if line == "ALSA": in_process, in_mixer, in_route, in_pcm, in_socket = False, False, False, True, False; continue
        parts = line.split("\t")
        if parts[0] == "CLOCK": result["clock"] = parts[1] if len(parts) > 1 else None
        elif parts[0] == "UPTIME": result["uptime"] = parts[1] if len(parts) > 1 else None
        elif parts[0] == "CLK_TCK" and len(parts) > 1:
            try: result["clk_tck"] = float(parts[1])
            except ValueError: pass
        elif parts[0] == "GAIN": result["gain"] = parts[1] if len(parts) > 1 else None
        elif parts[0] == "PROC" and len(parts) >= 10:
            pid = parts[1]
            try:
                result["processes"][pid] = {"pid": int(pid), "ppid": int(parts[2]), "comm": parts[3],
                    "state": parts[4], "utime_ticks": int(parts[5]), "stime_ticks": int(parts[6]),
                    "start_ticks": int(parts[7]), "rss_kib": int(parts[8] or 0), "exe_profile": parts[9]}
            except ValueError:
                continue
        elif parts[0] == "ENV" and len(parts) >= 4:
            result["env"].setdefault(parts[1], {})[parts[2]] = parts[3]
        elif parts[0] == "MIX_HEADPHONE":
            value = parts[1].strip().strip("[]") if len(parts) > 1 else "unknown"
            result["mixer"]["aux_headphone"] = value if value in ("on", "off") else "unknown"
        elif parts[0] == "MIX_DAC":
            result["mixer"]["aux_dac"] = parts[1].strip() if len(parts) > 1 else "unknown"
        elif in_route and line:
            result["route"].append(line.strip())
        elif in_socket and line:
            result["socket"].append(line.strip())
        elif in_pcm and line.startswith("PCM\t"):
            result["pcm"].append(line.strip())
    return result


def parse_remote(raw: str) -> tuple[dict, dict]:
    m = re.search(r"STATUS_BEGIN\s*\n?(\{.*?\})\s*\n?STATUS_END", raw, re.S)
    if not m:
        raise ValueError("station_status_missing")
    status = safe_status(json.loads(m.group(1)))
    return status, parse_tsv(raw)


def ssh_read(script: str, key: Path, timeout: float) -> tuple[str, int, int]:
    # Resolve the current station endpoint through root's existing `alisa`
    # alias on Ubuntu24; do not bind diagnostics to a DHCP address or lab port.
    inner = "ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o ConnectTimeout=8 alisa 'sh -s'"
    command = ["ssh", "-F", "/dev/null", "-i", str(key), "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
               "-o", "StrictHostKeyChecking=yes", "-p", "22", BASTION, inner]
    start = time.monotonic_ns()
    result = subprocess.run(command, input=script.encode(), capture_output=True, timeout=timeout)
    end = time.monotonic_ns()
    if result.returncode:
        raise RuntimeError(f"ssh_read_failed_{result.returncode}")
    return result.stdout.decode(errors="replace"), start, end


def collect_baseline(key: Path) -> dict:
    raw, started, received = ssh_read(SAMPLE_SCRIPT + BASELINE_SCRIPT, key, 25)
    status, system = parse_remote(raw)
    return {"host_poll_started_monotonic_ns": started, "host_poll_received_monotonic_ns": received,
            "captured_at_utc": datetime.now(timezone.utc).isoformat(), "status": status, "system": system,
            "native_package_version": manifest_version()}


def cpu_rss(current: dict, previous: dict | None, elapsed: float) -> dict:
    out = {}
    for pid, proc in current.get("processes", {}).items():
        ticks = proc["utime_ticks"] + proc["stime_ticks"]
        old = (previous or {}).get("processes", {}).get(pid)
        cpu = None
        if old and ticks >= old["utime_ticks"] + old["stime_ticks"] and elapsed > 0:
            hz = current.get("clk_tck", PROCESS_TICKS_PER_SECOND) or PROCESS_TICKS_PER_SECOND
            cpu = round((ticks - old["utime_ticks"] - old["stime_ticks"]) / hz / elapsed * 100, 2)
        out[pid] = {"comm": proc["comm"], "state": proc["state"], "cpu_pct_one_core": cpu,
                    "rss_kib": proc["rss_kib"], "exe_profile": proc["exe_profile"]}
    return out


def counter_delta(now: dict, before: dict, key: str) -> int | None:
    a, b = now.get(key), before.get(key)
    if type(a) is int and type(b) is int:
        return a - b if a >= b else a
    return None


def interval_rms(now: dict, before: dict) -> dict:
    current = now.get("audio", {}).get("pcm_metrics", {}).get("live_vqe", {}).get("vqe_output", {})
    prior = before.get("audio", {}).get("pcm_metrics", {}).get("live_vqe", {}).get("vqe_output", {})
    n0, n1 = prior.get("samples"), current.get("samples")
    if type(n0) is not int or type(n1) is not int or n1 <= n0:
        return {"samples_delta": 0, "rms_s16_counts": None}
    r0, r1 = prior.get("rms"), current.get("rms")
    if type(r0) not in (int, float) or type(r1) not in (int, float):
        return {"samples_delta": n1 - n0, "rms_s16_counts": None}
    square_delta = r1 * r1 * n1 - r0 * r0 * n0
    if square_delta < 0:  # defensive against counter reset/rounding
        return {"samples_delta": n1 - n0, "rms_s16_counts": None}
    old_peak, new_peak = prior.get("peak"), current.get("peak")
    peak_interval = new_peak if type(new_peak) is int and type(old_peak) is int and new_peak > old_peak else None
    return {"samples_delta": n1 - n0, "rms_s16_counts": round(math.sqrt(square_delta / (n1 - n0)), 4),
            "peak_cumulative_highwater": new_peak,
            "peak_exact_interval_if_highwater_advanced": peak_interval,
            "peak_interval_unavailable_when_highwater_unchanged": peak_interval is None}


def state_key(status: dict, system: dict) -> dict:
    audio = status.get("audio", {})
    native = status.get("native", {})
    return {"phase": status.get("phase"), "agent_connected": status.get("agent_connected"),
            "native_pid_set": sorted(p for p, v in system.get("processes", {}).items() if v.get("comm") == "alisa-standalon"),
            "focus_ready": native.get("focus_ready"), "native_state": native.get("native_state"),
            "microphone_bound": audio.get("microphone_bound"), "channel_open": audio.get("channel_open"),
            "ice_state": audio.get("connection", {}).get("ice_state"),
            "peer_state": audio.get("connection", {}).get("peer_state"),
            "data_channel_open": audio.get("connection", {}).get("data_channel_open"),
            "last_server_state": audio.get("last_server_state"),
            "aux_headphone": system.get("mixer", {}).get("aux_headphone"),
            "aux_dac": system.get("mixer", {}).get("aux_dac"),
            "route": system.get("route", [])}


def write_jsonl(fd: int, value: dict) -> None:
    data = (json.dumps(value, ensure_ascii=False, separators=(",", ":")) + "\n").encode()
    os.write(fd, data)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interval", type=float, default=1.0)
    parser.add_argument("--key", type=Path, default=Path.home() / "Documents/vps")
    parser.add_argument("--checkpoint", type=Path, default=CHECKPOINT_DEFAULT)
    parser.add_argument("--output", type=Path, default=OUTPUT_DEFAULT)
    parser.add_argument("--resume", action="store_true", help="reuse an existing checkpoint and append monitor rows")
    args = parser.parse_args()
    if not math.isfinite(args.interval) or args.interval < 1.0:
        parser.error("--interval must be at least 1 second")
    os.umask(0o077)
    args.checkpoint.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    args.output.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    os.chmod(args.checkpoint.parent, 0o700)
    os.chmod(args.output.parent, 0o700)
    lock_path = args.output.with_suffix(args.output.suffix + ".lock")
    lock_fd = os.open(lock_path, os.O_CREAT | os.O_RDWR, 0o600)
    try:
        fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        raise SystemExit("monitor_already_running")
    output_fd = os.open(args.output, os.O_CREAT | os.O_APPEND | os.O_WRONLY, 0o600)
    os.fchmod(output_fd, 0o600)
    if args.checkpoint.exists() and not args.resume:
        raise SystemExit("checkpoint_exists_refusing_overwrite")
    if args.resume and not args.checkpoint.exists():
        raise SystemExit("resume_checkpoint_missing")

    baseline, t0, t1 = ssh_read(BASELINE_SCRIPT, args.key, 25)
    hashes = {}
    version = None
    for line in baseline.splitlines():
        parts = line.split()
        if len(parts) == 2 and re.fullmatch(r"[0-9a-f]{64}", parts[0]):
            hashes[parts[1]] = parts[0]
        if line.startswith("VERSION\t"):
            version = line.split("\t", 1)[1].strip()
    first = collect_baseline(args.key)
    first["station_version"] = version
    first["component_sha256"] = hashes
    first["scope"] = "read-only state/counters only; no audio or transcript persisted"
    if not args.resume:
        checkpoint_data = json.dumps(first, ensure_ascii=False, indent=2).encode() + b"\n"
        cfd = os.open(args.checkpoint, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
        with os.fdopen(cfd, "wb") as f:
            f.write(checkpoint_data); f.flush(); os.fsync(f.fileno())

    previous_status = None
    previous_system = None
    previous_key = None
    previous_ns = None
    stopping = False
    def stop(_signum, _frame):
        nonlocal stopping
        stopping = True
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    cycle = time.monotonic()
    print(f"WORKING_NATIVE_1X monitor started; interval={args.interval:g}s; checkpoint={args.checkpoint}; log={args.output}", flush=True)
    while not stopping:
        host_start = time.monotonic_ns()
        wall = datetime.now(timezone.utc).isoformat()
        try:
            raw, remote_start, remote_end = ssh_read(SAMPLE_SCRIPT, args.key, 25)
            status, system = parse_remote(raw)
            current_key = state_key(status, system)
            current_ns = time.monotonic_ns()
            elapsed = ((current_ns - previous_ns) / 1e9) if previous_ns else None
            audio = status.get("audio", {})
            old_audio = (previous_status or {}).get("audio", {})
            event_delta = {}
            for name, count in audio.get("event_types", {}).items():
                old = old_audio.get("event_types", {}).get(name, 0)
                if type(old) is int and count >= old and count > old:
                    event_delta[name] = count - old
                elif type(old) is int and count < old:
                    event_delta[name] = count
            changes = previous_key is not None and current_key != previous_key
            row = {"schema": 1, "utc": wall, "host_poll_started_monotonic_ns": host_start,
                   "host_poll_received_monotonic_ns": current_ns,
                   "station_poll_started_monotonic_ns": remote_start,
                   "station_poll_received_monotonic_ns": remote_end,
                   "station_clock": system.get("clock"), "station_uptime": system.get("uptime"),
                   "event": "state_change" if changes else ("baseline" if previous_status is None else "sample"),
                   "state_before": previous_key if changes else None, "state_after": current_key if changes else None,
                   "native_phase": status.get("phase"), "agent_connected": status.get("agent_connected"),
                   "calls": status.get("calls"), "open_source": status.get("open_source"),
                   "focus_ready": status.get("native", {}).get("focus_ready"),
                   "native_state": status.get("native", {}).get("native_state"),
                   "processes": cpu_rss(system, previous_system, elapsed or 0),
                   "aux_mixer": system.get("mixer"), "route": system.get("route"),
                   "microphone_socket": system.get("socket"),
                   "microphone_frames": audio.get("microphone_frames"),
                   "microphone_frames_delta": counter_delta(audio, old_audio, "microphone_frames") if previous_status else None,
                   "microphone_read_errors": audio.get("microphone_read_errors"),
                   "vqe_interval": interval_rms(status, previous_status or {}) if previous_status else None,
                   "vqe_cumulative": audio.get("pcm_metrics", {}).get("live_vqe", {}).get("vqe_output"),
                   "opus_input": audio.get("pcm_metrics", {}).get("live_vqe", {}).get("opus_input"),
                   "server_state": audio.get("last_server_state"), "server_event_deltas": event_delta,
                   "audible_blocks": audio.get("audible_blocks"),
                   "audible_blocks_delta": counter_delta(audio, old_audio, "audible_blocks") if previous_status else None,
                   "connection": audio.get("connection"), "neteq": audio.get("neteq"),
                   "continuity": audio.get("microphone_continuity"), "outbound_rtp": audio.get("outbound_rtp")}
            write_jsonl(output_fd, row)
            os.fsync(output_fd)
            if previous_status is None:
                print(json.dumps({"baseline_written": True, "phase": status.get("phase"),
                                  "focus_ready": status.get("native", {}).get("focus_ready"),
                                  "ice": audio.get("connection", {}).get("ice_state"),
                                  "data_channel_open": audio.get("connection", {}).get("data_channel_open")}), flush=True)
            elif changes:
                print("state_change monotonic_ns=" + str(current_ns), flush=True)
            previous_status, previous_system, previous_key, previous_ns = status, system, current_key, current_ns
        except Exception as exc:
            now = time.monotonic_ns()
            write_jsonl(output_fd, {"schema": 1, "utc": wall, "host_poll_started_monotonic_ns": host_start,
                                    "host_poll_received_monotonic_ns": now, "event": "sample_error",
                                    "error_class": type(exc).__name__})
            os.fsync(output_fd)
            print("sample_error=" + type(exc).__name__, flush=True)
        cycle += args.interval
        time.sleep(max(0.0, cycle - time.monotonic()))
    print("WORKING_NATIVE_1X monitor stopped", flush=True)
    os.close(output_fd)
    os.close(lock_fd)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
