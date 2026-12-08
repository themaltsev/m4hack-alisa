#!/usr/bin/env python3
"""Append-only, allowlisted telemetry for Alisa Voice Native.

Run as the workstation user, inside the existing Station network namespace.
Never persists raw native status, audio, transcript, cookies, tokens, SDP or ICE
addresses. Session IDs are generated locally when a Voice phase is observed.
Network diagnostics are limited to counters exported by the native status API;
this collector does not capture packets or inspect audio payloads.
"""
from __future__ import annotations

import argparse
import fcntl
import json
import os
import re
import signal
import sys
import time
import uuid
from datetime import datetime, timezone
from pathlib import Path

RELEASE = Path(os.environ.get(
    "ALISA_NATIVE_RELEASE_ROOT",
    Path.home() / ".local/share/m4hack-alisa-native/releases/v0.3.12/alisa-voice-linux",
))
sys.path.insert(0, str(RELEASE))

from alisa_cli import runtime, state  # noqa: E402

PHASES = {"stopped", "idle", "connecting", "active", "stopping"}
OPEN_SOURCES = {"voice_command", "control"}
ICE_STATES = {"new", "checking", "connected", "completed", "failed", "disconnected", "closed"}
PEER_STATES = {"new", "connecting", "connected", "failed", "disconnected", "closed"}
SERVER_STATES = {"listening", "thinking", "speaking", "idle", "unknown"}
SERVER_CLOSE_REASONS = {"goodbye", "error", "eof", "timeout", "unknown"}
COUNTERS = {
    "focus_ready", "commands", "microphone_frames", "microphone_nonzero",
    "microphone_read_errors", "muted_frames", "sent", "received",
    "audible_blocks", "rendered_blocks", "render_failure_blocks",
    "render_failure_events", "alsa_underruns", "uplink_rejected",
    "audio_pipeline_revision", "jitter_ms", "max_arrival_gap_ms",
    "max_encode_us", "max_render_us", "max_write_us", "clock_resets",
    "ssrc_changes", "idle_restarts", "interruptions", "reserve_ms",
    "rss_kib", "recognition_starts", "wake_blocks", "native_state", "nonzero",
}
FLAGS = {
    "agent_connected", "microphone_bound", "channel_open", "open_cue_played",
    "data_channel_open", "gathered", "assistant_text_seen", "probe_reply_match",
    "success",
}
METRIC_KEYS = {
    "phase", "open_source", "agent_connected", "native", "audio", "last_call",
    "error", "connection", "ice_state", "peer_state", "data_channel_open",
    "last_server_state", "server_close", "reason", "milestones_ms", "uplink_rejected",
    "neteq", "audio_engine", "mode", "calls", "event_types", "identity_shapes",
    *COUNTERS, *FLAGS,
}

# Only fixed local audio states pass. Arbitrary server strings are discarded.
AUDIO_ENGINES = {"alsa", "opus", "native", "unknown", "WebRTC NetEq"}
NATIVE_MODES = {"idle", "chat", "unknown"}
WIRE_FORMATS = {"wrapped", "flat", "unknown"}
EVENT_TYPES = {
    "session_bootstrap", "startup_telemetry", "state_update", "thinking_update",
    "conversation_update", "chat_message_delta", "relay_message_processed",
    "spawn_update", "goodbye", "error", "session.error",
    "input_audio_buffer.speech_started", "input_audio_buffer.speech_stopped",
    "input_audio_buffer.committed", "conversation.item.input_audio_transcription.delta",
    "conversation.item.input_audio_transcription.completed",
    "conversation.item.input_audio_transcription.failed", "response.created",
    "response.output_item.added", "response.audio.delta", "response.audio.done",
    "response.done",
}
NETEQ_KEYS = {
    "buffer_flushes", "concealed_samples", "concealment_events", "current_delay_ms",
    "discarded_packets", "insert_errors", "inserted_samples", "interruption_count",
    "interruption_duration_ms", "late_packets", "mean_delay_ms", "packets",
    "removed_samples", "render_errors", "silent_concealed_samples", "target_delay_ms",
    "total_samples",
}
MILESTONE_KEYS = {
    "channel_open", "first_mic_frame", "first_nonzero_uplink", "first_uplink",
    "first_audio", "goodbye",
}
SERVER_CLOSE_DETAILS = {
    "internal_error", "server_error", "timeout", "session_timeout", "eof",
    "cancelled", "unknown",
}
ERROR_CODES = {
    "microphone_setup_failed", "microphone_bind_failed", "native_focus_not_ready",
    "station_agent_unavailable", "control_unavailable", "state_unavailable",
    "voice_signaling_html_403", "voice_signaling_browser_challenge_403",
    "voice_signaling_upstream_403", "voice_signaling_upstream_401",
    "voice_signaling_upstream_429", "voice_signaling_failed",
}
TERMINATION_CAUSES = {
    "server_event", "transport_failure", "native_exception", "run_complete",
    "local_stop", "not_stopped",
}
STOP_ORIGINS = {
    "none", "voice_command", "control_command", "agent_shutdown", "daemon_shutdown",
    "exception_cleanup", "run_complete", "destructor", "server_event", "transport_failure",
}
TERMINAL_EVENTS = {"none", "goodbye", "error", "session.error"}


def number_map(value: object, allowed: set[str]) -> dict[str, int | float]:
    if not isinstance(value, dict):
        return {}
    return {
        key: value[key] for key in allowed
        if type(value.get(key)) in (int, float)
    }


def copy_packet_sample_sizes(value: object) -> list[list[int]]:
    """Keep only bounded (PCM samples per packet, packet count) aggregates."""
    if not isinstance(value, list):
        return []
    result = []
    for pair in value[:16]:
        if (isinstance(pair, (list, tuple)) and len(pair) == 2
                and all(type(item) is int for item in pair)
                and 0 <= pair[0] <= 8192 and 0 <= pair[1] <= 1_000_000_000):
            result.append([pair[0], pair[1]])
    return result


def copy_pcm_levels(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for key in ("uplink_samples", "downlink_samples", "uplink_peak", "downlink_peak"):
        item = value.get(key)
        if type(item) is int and 0 <= item <= 1_000_000_000_000:
            result[key] = item
    for key in ("uplink_rms", "downlink_rms"):
        item = value.get(key)
        if type(item) in (int, float) and 0 <= item <= 32768:
            result[key] = item
    return result


PCM_METRIC_FIELDS = {
    "samples": (0, 10**12), "frames": (0, 10**10),
    "peak": (0, 32768), "clipped_samples": (0, 10**12),
    "near_silence_samples": (0, 10**12),
}


def copy_pcm_stage(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for key, (low, high) in PCM_METRIC_FIELDS.items():
        item = value.get(key)
        if type(item) is int and low <= item <= high:
            result[key] = item
    for key in ("rms", "clipping_fraction", "silence_fraction", "frame_rms_p10_proxy"):
        item = value.get(key)
        if type(item) in (int, float) and 0 <= item <= 32768:
            result[key] = item
    dc = value.get("dc_offset")
    if type(dc) in (int, float) and -32768 <= dc <= 32767:
        result["dc_offset"] = dc
    return result


def copy_pcm_metrics(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for group, stages in (("live_vqe", {"vqe_output", "opus_input", "opus_local_decode"}),
                          ("synthetic_pcm_probe", {"opus_input", "opus_local_decode"})):
        source = value.get(group)
        if not isinstance(source, dict):
            continue
        copied = {name: stage for name in stages
                  if (stage := copy_pcm_stage(source.get(name)))}
        if copied:
            result[group] = copied
    neteq = copy_pcm_stage(value.get("neteq_output"))
    if neteq:
        result["neteq_output"] = neteq
    return result


def copy_microphone_continuity(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = number_map(value, {"datagrams", "samples", "bad_datagrams",
                                "recv_gaps_over_25ms", "max_recv_gap_us"})
    sizes = value.get("packet_sample_counts")
    if isinstance(sizes, dict):
        copied = {}
        for key, count in list(sizes.items())[:16]:
            if isinstance(key, str) and key.isdigit() and 0 <= int(key) <= 8192 \
                    and type(count) is int and 0 <= count <= 10**9:
                copied[key] = count
        if copied:
            result["packet_sample_counts"] = copied
    return result


def copy_outbound_rtp(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    return number_map(value, {"attempts", "accepted", "timestamp_step_errors",
                              "last_timestamp", "send_gaps_over_25ms", "max_send_gap_us",
                              "expected_timestamp_step"})


def copy_test_capture(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for key in ("armed", "ready", "failed"):
        if type(value.get(key)) is bool:
            result[key] = value[key]
    count = value.get("samples_written")
    if type(count) is int and 0 <= count <= 16000 * 3:
        result["samples_written"] = count
    capture_id = value.get("capture_id")
    if isinstance(capture_id, str) and re.fullmatch(r"vqe-[0-9]{1,12}-[0-9]{1,20}-[0-9]{1,12}", capture_id):
        result["capture_id"] = capture_id
    if type(value.get("sample_rate_hz")) is int and value["sample_rate_hz"] == 16000:
        result["sample_rate_hz"] = 16000
    if type(value.get("requested_duration_ms")) is int and value["requested_duration_ms"] == 3000:
        result["requested_duration_ms"] = 3000
    for key in ("armed_monotonic_ns", "first_sample_monotonic_ns", "completed_monotonic_ns"):
        stamp = value.get(key)
        if type(stamp) is int and 0 <= stamp <= 2**63 - 1:
            result[key] = stamp
    return result


def copy_termination(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for key, allowed in (("cause", TERMINATION_CAUSES), ("stop_origin", STOP_ORIGINS),
                         ("terminal_event", TERMINAL_EVENTS)):
        item = value.get(key)
        if item in allowed:
            result[key] = item
    if type(value.get("server_ended")) is bool:
        result["server_ended"] = value["server_ended"]
    peer_state = value.get("peer_state")
    if peer_state in PEER_STATES:
        result["peer_state"] = peer_state
    for key in ("error_code", "daemon_exception_code"):
        code = value.get(key)
        if isinstance(code, str) and re.fullmatch(r"[a-z0-9_]{1,80}", code):
            result[key] = code
    return result


def copy_connection(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for key, allowed in (("ice_state", ICE_STATES), ("peer_state", PEER_STATES)):
        item = value.get(key)
        if item in allowed:
            result[key] = item
    for key in ("data_channel_open", "gathered"):
        if type(value.get(key)) is bool:
            result[key] = value[key]
    return result


def copy_server_close(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    reason = value.get("reason")
    if reason in SERVER_CLOSE_REASONS:
        result["reason"] = reason
    detail = value.get("detail")
    if detail in SERVER_CLOSE_DETAILS:
        result["detail"] = detail
    code = value.get("code")
    if type(code) is int and 0 <= code <= 999:
        result["code"] = code
    return result


def copy_audio(value: object) -> dict:
    if not isinstance(value, dict):
        return {}
    result = {}
    for key in COUNTERS | FLAGS:
        item = value.get(key)
        if key in COUNTERS and type(item) is int:
            result[key] = item
        elif key in FLAGS and type(item) is bool:
            result[key] = item
    engine = value.get("audio_engine")
    if engine in AUDIO_ENGINES:
        result["audio_engine"] = engine
    if value.get("mode") in NATIVE_MODES:
        result["mode"] = value["mode"]
    if value.get("wire_format") in WIRE_FORMATS:
        result["wire_format"] = value["wire_format"]
    if isinstance(value.get("neteq"), dict):
        result["neteq"] = number_map(value["neteq"], NETEQ_KEYS)
    packet_sizes = copy_packet_sample_sizes(value.get("packet_sample_sizes"))
    if packet_sizes:
        result["packet_sample_sizes"] = packet_sizes
    pcm_levels = copy_pcm_levels(value.get("pcm_levels"))
    if pcm_levels:
        result["pcm_levels"] = pcm_levels
    termination = copy_termination(value.get("termination"))
    if termination:
        result["termination"] = termination
    pcm_metrics = copy_pcm_metrics(value.get("pcm_metrics"))
    if pcm_metrics:
        result["pcm_metrics"] = pcm_metrics
    for key, copier in (("microphone_continuity", copy_microphone_continuity),
                        ("outbound_rtp", copy_outbound_rtp),
                        ("test_phrase_capture", copy_test_capture)):
        copied = copier(value.get(key))
        if copied:
            result[key] = copied
    if isinstance(value.get("event_types"), dict):
        result["event_types"] = number_map(value["event_types"], EVENT_TYPES)
    connection = copy_connection(value.get("connection"))
    if connection:
        result["connection"] = connection
    state = value.get("last_server_state")
    if state in SERVER_STATES:
        result["last_server_state"] = state
    if isinstance(value.get("server_close"), dict):
        safe_close = copy_server_close(value["server_close"])
        if safe_close:
            result["server_close"] = safe_close
    return result


def sanitize_status(current: object) -> dict:
    """Keep only structured state/counters; never serialize the input object."""
    if not isinstance(current, dict):
        return {"phase": "unknown"}
    result = {}
    phase = current.get("phase")
    result["phase"] = phase if phase in PHASES else "unknown"
    if type(current.get("agent_connected")) is bool:
        result["agent_connected"] = current["agent_connected"]
    mode = current.get("mode")
    if mode in {"native", "bridge"}:
        result["mode"] = mode
    if type(current.get("calls")) is int:
        result["calls"] = current["calls"]
    error = current.get("error")
    if isinstance(error, str) and error:
        result["error"] = error if error in ERROR_CODES else "other"
    source = current.get("open_source")
    if source in OPEN_SOURCES:
        result["open_source"] = source
    if isinstance(current.get("native"), dict):
        result["native"] = copy_audio(current["native"])
    if isinstance(current.get("audio"), dict):
        result["audio"] = copy_audio(current["audio"])

    connection = copy_connection(current.get("connection"))
    if connection:
        result["connection"] = connection
    server = current.get("last_server_state")
    if server in SERVER_STATES:
        result["last_server_state"] = server

    call = current.get("last_call")
    if isinstance(call, dict):
        safe_call = copy_audio(call)
        connection = copy_connection(call.get("connection"))
        if connection:
            safe_call["connection"] = connection
        server = call.get("last_server_state")
        if server in SERVER_STATES:
            safe_call["last_server_state"] = server
        close = call.get("server_close")
        safe_close = copy_server_close(close)
        if safe_close:
            safe_call["server_close"] = safe_close
        milestones = number_map(call.get("milestones_ms"), MILESTONE_KEYS)
        if milestones:
            safe_call["milestones_ms"] = milestones
        if isinstance(call.get("event_types"), dict):
            events = number_map(call["event_types"], EVENT_TYPES)
            if events:
                safe_call["event_types"] = events
        if safe_call:
            result["last_call"] = safe_call
    return result


def state_markers(status: dict) -> dict:
    """Return only lifecycle markers; no free text or conversation content."""
    native = status.get("native") or {}
    audio = status.get("audio") or {}
    call = status.get("last_call") or {}
    active_connection = audio.get("connection") or status.get("connection") or {}
    closed_connection = call.get("connection") or {}
    connection = active_connection or closed_connection
    markers = {
        "phase": status.get("phase"),
        "mode": status.get("mode"),
        "open_source": status.get("open_source"),
        "agent_connected": status.get("agent_connected"),
        "native_mode": native.get("mode"),
        "native_state": native.get("native_state"),
        "focus_ready": native.get("focus_ready"),
        "recognition_starts": native.get("recognition_starts"),
        "wake_blocks": native.get("wake_blocks"),
        "commands": native.get("commands"),
        "microphone_bound": audio.get("microphone_bound", call.get("microphone_bound")),
        "channel_open": audio.get("channel_open", call.get("channel_open")),
        "ice_state": connection.get("ice_state"),
        "peer_state": connection.get("peer_state"),
        "data_channel_open": connection.get("data_channel_open"),
        "server_state": status.get("last_server_state") or call.get("last_server_state"),
        "assistant_text_seen": call.get("assistant_text_seen", audio.get("assistant_text_seen")),
        "success": call.get("success", audio.get("success")),
        "event_types": call.get("event_types", audio.get("event_types")),
        "server_close": call.get("server_close", audio.get("server_close")),
        "termination": call.get("termination", audio.get("termination")),
        "error": status.get("error"),
    }
    return {key: value for key, value in markers.items() if value is not None}


def session_transition(phase: str, session_id: str | None) -> tuple[str | None, str | None]:
    """Return (next ID, event); IDLE/STOPPED closes the observed session."""
    if phase in {"connecting", "active"} and session_id is None:
        return uuid.uuid4().hex, "session_start"
    if phase in {"idle", "stopped"} and session_id is not None:
        return session_id, "session_end"
    return session_id, None


REMOTE_RESOURCES = r"""set -eu
set -- $(head -n 1 /proc/stat)
shift
total=0
for value in "$@"; do total=$((total + value)); done
idle=$(( ${4:-0} + ${5:-0} ))
cores=$(awk '/^cpu[0-9]+ / {n++} END {print n+0}' /proc/stat)
mem_total=$(awk '/^MemTotal:/ {print $2}' /proc/meminfo)
mem_available=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo)
load=$(awk '{print $1}' /proc/loadavg)
printf 'system %s %s %s %s %s\n' "$total" "$idle" "$cores" "$mem_total" "$mem_available"
printf 'load %s\n' "$load"
for path in /proc/[0-9]*/stat; do
  [ -r "$path" ] || continue
  pid=${path#/proc/}; pid=${pid%/stat}
  name=$(cat "/proc/$pid/comm" 2>/dev/null || true)
  # Linux comm is limited to 15 visible bytes; the Station reports
  # `alisa-standalon` for the `alisa-standalone` executable.
  [ "$name" = alisa-standalone ] || [ "$name" = alisa-standalon ] || continue
  line=$(cat "$path" 2>/dev/null || true)
  [ -n "$line" ] || continue
  set -- $line
  shift 13
  ticks=$(( $1 + $2 ))
  rss=$(awk '/^VmRSS:/ {print $2+0}' "/proc/$pid/status" 2>/dev/null || echo 0)
  printf 'process %s %s %s\n' "$pid" "$ticks" "$rss"
done
"""


def resources(config) -> dict:
    raw = runtime.Station(config).run(REMOTE_RESOURCES, timeout=8).stdout.decode(errors="replace")
    result = {"process_count": 0, "native_rss_kib": 0}
    for line in raw.splitlines():
        fields = line.split()
        if not fields:
            continue
        if fields[0] == "system" and len(fields) == 6:
            result.update({
                "system_ticks": int(fields[1]), "idle_ticks": int(fields[2]),
                "cpu_cores": int(fields[3]), "memory_total_kib": int(fields[4]),
                "memory_available_kib": int(fields[5]),
            })
        elif fields[0] == "load" and len(fields) == 2:
            result["load_1m"] = float(fields[1])
        elif fields[0] == "process" and len(fields) == 4:
            result["process_count"] += 1
            result["process_ticks"] = result.get("process_ticks", 0) + int(fields[2])
            result["native_rss_kib"] += int(fields[3])
    return result


def cpu_delta(previous: dict | None, current: dict) -> dict:
    if not previous or not all(k in previous and k in current for k in ("system_ticks", "idle_ticks")):
        return {}
    total = current["system_ticks"] - previous["system_ticks"]
    idle = current["idle_ticks"] - previous["idle_ticks"]
    if total <= 0:
        return {}
    result = {"system_busy_percent": round(100 * max(0, total - idle) / total, 2)}
    proc = current.get("process_ticks", 0) - previous.get("process_ticks", 0)
    result["native_cpu_percent_one_core"] = round(
        100 * max(0, proc) * max(1, current.get("cpu_cores", 1)) / total, 2
    )
    return result


class JsonlWriter:
    def __init__(self, path: Path, limit: int = 16 * 1024 * 1024):
        self.path = path
        self.limit = limit
        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.path.parent.chmod(0o700)
        self.lock = open(str(path) + ".lock", "a", encoding="ascii")
        os.chmod(self.lock.name, 0o600)
        fcntl.flock(self.lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)

    def write(self, row: dict) -> None:
        encoded = (json.dumps(row, ensure_ascii=False, separators=(",", ":")) + "\n").encode()
        if self.path.exists() and self.path.stat().st_size + len(encoded) > self.limit:
            for index in (2, 1):
                old = self.path.with_name(self.path.name + f".{index}")
                new = self.path.with_name(self.path.name + f".{index + 1}")
                if old.exists():
                    os.replace(old, new)
            if self.path.exists():
                os.replace(self.path, self.path.with_name(self.path.name + ".1"))
        fd = os.open(self.path, os.O_CREAT | os.O_APPEND | os.O_WRONLY | getattr(os, "O_NOFOLLOW", 0), 0o600)
        try:
            os.fchmod(fd, 0o600)
            with os.fdopen(fd, "ab", closefd=False) as handle:
                handle.write(encoded)
                handle.flush()
                os.fsync(fd)
        finally:
            os.close(fd)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interval", type=float, default=0.5)
    parser.add_argument("--resource-interval", type=float, default=2.0)
    parser.add_argument("--output", type=Path, default=state.HOME / "native/diagnostics/native-telemetry.jsonl")
    parser.add_argument("--once", action="store_true", help="write one sanitized sample and exit")
    args = parser.parse_args(argv)
    if not 0.25 <= args.interval <= 30:
        parser.error("--interval must be between 0.25 and 30 seconds")
    if not 1 <= args.resource_interval <= 30:
        parser.error("--resource-interval must be between 1 and 30 seconds")
    os.umask(0o077)
    config = state.load("native")
    writer = JsonlWriter(args.output)
    stopping = False

    def stop(_signum, _frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    previous_resources = None
    session_id = None
    session_started_ns = None
    previous_markers = None
    last_resources = {}
    next_resource_sample = 0.0
    print("Native telemetry collector active; only allowlisted counters are persisted.", flush=True)
    while not stopping:
        cycle_started = time.monotonic()
        mono_ns = time.monotonic_ns()
        wall_ns = time.time_ns()
        status_response_monotonic_ns = None
        try:
            raw_status = runtime.status(config)
            status_response_monotonic_ns = time.monotonic_ns()
            safe = sanitize_status(raw_status)
            phase = safe["phase"]
            if cycle_started >= next_resource_sample:
                res = resources(config)
                res.update(cpu_delta(previous_resources, res))
                previous_resources = res
                last_resources = res
                next_resource_sample = cycle_started + args.resource_interval
            next_id, transition = session_transition(phase, session_id)
            if transition == "session_start":
                session_id = next_id
                session_started_ns = mono_ns
            markers = state_markers(safe)
            state_changed = previous_markers is not None and markers != previous_markers
            event = transition or ("state_change" if state_changed else "sample")
            row = {
                "schema": 2,
                "utc": datetime.fromtimestamp(wall_ns / 1e9, timezone.utc).isoformat(),
                "timestamp_ms": wall_ns // 1_000_000,
                "wall_ns": wall_ns,
                "monotonic_ns": mono_ns,
                "status_response_monotonic_ns": status_response_monotonic_ns,
                "elapsed_ms": ((mono_ns - session_started_ns) // 1_000_000
                               if session_started_ns is not None else None),
                "event": event,
                "session_id": session_id,
                "previous_state": previous_markers if state_changed else None,
                "current_state": markers if state_changed else None,
                "status": safe,
                "resources": last_resources,
            }
            writer.write(row)
            previous_markers = markers
            if transition == "session_end":
                session_id = None
                session_started_ns = None
        except Exception as error:  # Never persist arbitrary exception text or SSH output.
            writer.write({
                "schema": 2,
                "utc": datetime.fromtimestamp(wall_ns / 1e9, timezone.utc).isoformat(),
                "timestamp_ms": wall_ns // 1_000_000,
                "wall_ns": wall_ns,
                "monotonic_ns": mono_ns,
                "status_response_monotonic_ns": status_response_monotonic_ns,
                "elapsed_ms": ((mono_ns - session_started_ns) // 1_000_000
                               if session_started_ns is not None else None),
                "event": "sample_error",
                "session_id": session_id,
                "error_class": type(error).__name__,
            })
        if args.once or stopping:
            break
        time.sleep(max(0.0, cycle_started + args.interval - time.monotonic()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
