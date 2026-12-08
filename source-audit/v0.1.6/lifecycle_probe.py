#!/usr/bin/env python3
"""Read-only, bounded lifecycle observation; no PCM, credentials or speech."""
import argparse
import json
import re
import subprocess
import time

REMOTE = r'''
printf 'UPTIME '; cat /proc/uptime
grep -E 'gpio-414[[:space:]]' /sys/kernel/debug/gpio
for f in /proc/asound/card0/pcm*c/sub0/status; do
    echo "PCM $f"
    grep -E '^state:|^owner_pid|^trigger_time|^hw_ptr|^appl_ptr|^closed$' "$f"
    p=$(awk '/^owner_pid/{print $3}' "$f")
    if [ -n "$p" ]; then
        grep -E '^Tgid:|^Pid:|^Name:' "/proc/$p/status" 2>/dev/null
    fi
done
echo NATIVE
/data/opt/alisa-standalone/run.sh status
'''

def parse_snapshot(raw):
    head, sep, body = raw.partition('\nNATIVE\n')
    result = {"kind": "lifecycle_snapshot", "pcm": {}}
    current = None
    for line in head.splitlines():
        if line.startswith("UPTIME "):
            result["uptime_s"] = float(line.split()[1])
        elif line.lstrip().startswith("gpio-414 "):
            match = re.search(r'\bin\s+(hi|lo)\b', line)
            result["gpio414"] = {"hi": 1, "lo": 0}.get(match.group(1)) if match else None
        elif line.startswith("PCM "):
            current = {}
            result["pcm"][line[4:]] = current
        elif current is not None:
            if line == "closed":
                current["state"] = "closed"
            elif ":" in line:
                key, value = line.split(":", 1)
                if key.strip() in {"state", "owner_pid", "trigger_time", "hw_ptr", "appl_ptr", "Tgid", "Pid", "Name"}:
                    current[key.strip()] = value.strip()
    try:
        status = json.loads(body) if sep else {}
        result["native"] = {k: status[k] for k in ("calls", "phase", "pid", "agent_connected") if k in status}
    except (ValueError, TypeError):
        result["native_status_unavailable"] = True
    return result

def parse_loss(line):
    marker = "Lossy column finalized: "
    if marker not in line:
        return None
    prefix, data = line.split(marker, 1)
    try:
        event = json.loads(data)
        stages = event["stages"]
        timestamp = re.search(r'\[([0-9-]+ [0-9:.]+)\]', prefix)
        proc = re.search(r'\[(\d+):(\d+)\]', prefix)
        return {"kind": "stock_chunk_loss", "timestamp": timestamp.group(1) if timestamp else None,
                "pid": int(proc.group(1)) if proc else None,
                "window": int(event["windowIndex"]), "first_sequence": int(event["firstSequenceNumber"]),
                "forced": event.get("forcedFinalization") is True,
                "stages": {k: {"lost": v.get("lostFromUpstreamChunks"), "chunks": v.get("chunks")}
                           for k, v in stages.items() if k in ("vqe_processed", "audio_source_delivered", "audio_stream_stored", "audio_consumed")}}
    except (ValueError, KeyError, TypeError, AttributeError):
        return None

def ssh(host, command, timeout):
    return subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=3", "--", host, command],
                          capture_output=True, text=True, timeout=timeout, check=False)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--host", default="alisa")
    p.add_argument("--duration", type=int, default=90, choices=range(1,181), metavar="1..180")
    args = p.parse_args()
    def emit(obj):
        obj["host_monotonic_ns"] = time.monotonic_ns()
        print(json.dumps(obj), flush=True)
    end = time.monotonic() + args.duration
    while time.monotonic() < end:
        try:
            r = ssh(args.host, REMOTE, min(5, max(.1,end-time.monotonic())))
            emit(parse_snapshot(r.stdout) if r.returncode == 0 else {"kind":"snapshot_failed","exit":r.returncode})
        except subprocess.TimeoutExpired:
            emit({"kind":"snapshot_timeout"})
        time.sleep(min(1, max(0,end-time.monotonic())))
    try:
        r = ssh(args.host, "grep -ah 'Lossy column finalized:' /data/quasar/daemons_logs/maind.log.1 /data/quasar/daemons_logs/maind.log 2>/dev/null | tail -n 200", 5)
        for line in r.stdout.splitlines():
            event = parse_loss(line)
            if event: emit(event)
    except subprocess.TimeoutExpired:
        emit({"kind":"stock_log_timeout"})

if __name__ == "__main__":
    main()
