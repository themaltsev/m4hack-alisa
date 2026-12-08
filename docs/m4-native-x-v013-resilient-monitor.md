# M4 Native X v0.1.3: station-local monitoring and reconnectable upload

## Scope

The monitor reads `alisa-standalone status` and `/sys/class/gpio/gpio414/value`
only. GPIO polarity observed on this Mini 2: `0` = physically muted, `1` =
unmuted. It never writes GPIO, restarts Native/Quasar, or changes the audio
path. It stores only numeric PCM levels/counters/transport metrics, fixed
allowlisted server event names, GPIO transitions, and sampling-gap markers.
It does not store raw status JSON, transcripts, session IDs, SSRCs, network
addresses, credentials, or audio payloads.

## Storage and execution

- Station-local ring: `/tmp/m4native-diag-v013/metrics.jsonl` and three rotated
  segments, each capped at 2 MiB (8 MiB total). `/tmp` is tmpfs; this avoids
  further writes to the nearly full UBIFS system volume, but the station ring
  is lost on reboot.
- Station sampler reads GPIO every 100 ms and invokes the read-only status API
  at most every 2 seconds. A status operation is terminated after 6 seconds;
  timeout/resume and PCM interval gaps are recorded. It also detects when
  Native's exported 6,000-interval PCM history stops advancing while mic-frame
  counters continue. PCM levels are emitted only during an active call and
  only once per observed interval index. Each status response contributes all
  still-unseen pairs from Native's 200-entry VQE/pre-Opus history; index jumps
  are explicit gap rows. The interval's monotonic timestamp aligns PCM with
  the independently sampled physical MUTE GPIO transitions.
- Ubuntu puller checks every 5 seconds and starts a fresh, key-pinned SSH
  connection each time. Failed connections are logged (rate-limited) and
  retried; the station ring keeps collecting during an outage. Ubuntu retains
  four 16 MiB log segments.

The collector is intentionally not registered for boot autostart. A reboot
requires starting it again, and also clears the station-local tmpfs ring.

## Start / stop

Install the `.sh` and `.awk` files into `/tmp/m4native-diag-v013`, then start:

```sh
nohup /bin/sh /tmp/m4native-diag-v013/collector.sh >/dev/null 2>&1 </dev/null &
```

On Ubuntu, start the reconnecting uploader:

```sh
nohup python3 /path/to/m4_native_x_v013_station_uploader.py >/dev/null 2>&1 </dev/null &
```

Stop only the monitor processes with their recorded PID files. Do not stop or
restart `alisa-standalone`, Quasar, VPN, or audio services as part of monitor
maintenance.

## Known environment finding (2026-12-08)

`alisa` resolves to `10.77.0.97:2222` from the workstation but that path timed
out. The address currently observed on the station is `192.168.10.245/24` on
`wlan0`; SSH by the existing pinned host key on `192.168.10.245:22` succeeds.
The two addresses resolve to the station's observed MAC
`3c:0b:4f:ae:cf:86`; the timeout is a stale route/alias mismatch, not evidence
that the station's Dropbear process is down. The new uploader uses MAC-based
neighbor discovery on Ubuntu and falls back to `.245`; it does not edit SSH or
network configuration.

The former workstation poller also held one long SSH stream, requested the
large full status document every 500 ms, had no per-read deadline/reconnect,
and left a status loop attached to Dropbear. That design stopped producing
useful host samples on transport trouble and added avoidable load. The station
sampler now uses a bounded local ring; the uploader makes independent,
time-bounded SSH pulls and retries without interrupting collection.

Native v0.1.3 exposes at most 6,000 PCM intervals (10 minutes at 100 ms) in
its status ring. After that, the monitor records `pcm_interval_source_stalled`
if mic-frame counters advance but the exported PCM interval index does not.
This is a telemetry-export limit; this monitor does not alter Native code.
