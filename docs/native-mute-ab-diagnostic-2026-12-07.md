# Original Native MUTE A/B diagnostic

## Scope and protected baseline

Prepared for Alisa Voice **0.3.12 Native** on Mini 2. This procedure does not
change or restart Original Native, touch its profile, network, VPN, gain or
firmware, write GPIO, or automate the physical MUTE switch.

The successful call **#21** (`calls=21`) is the control point captured on
2026-12-07 at 13:49:12 MSK. Its sanitized status/`last_call` is kept at
`/home/user/.local/state/alisa-voice/native/diagnostics/mute-repro-last-call-20261207.json`
(mode 0600). It records a successful reply, 59 audible blocks, 12 text deltas,
2,235 mic frames / 889 nonzero frames, zero read errors, ICE completed, Peer
connected, DataChannel open. This is a whole-call aggregate, not a mute-window
trace. No separate PCM RMS/peak or server-event timestamps were in #21.

## Station-local sampler

[`scripts/native_station_local_monitor.py`](../scripts/native_station_local_monitor.py)
opens one SSH tunnel, then runs the read-only GPIO/status sampling loop on the
station itself. Thus SSH transport latency does not define sample intervals:
each row is bracketed by station `/proc/uptime`; the requested interval is
150 ms (configurable from 100 to 200 ms). A local timing probe measured three
`alisa-standalone status <state>` calls at about 20 ms each. At 150 ms this is
approximately 13% of one core while sampling; actual per-row timing is saved
and should be reviewed before interpreting results.

The collector reads `gpio414` through its read-only sysfs value (`0` muted,
`1` unmuted; unknown is retained as unknown), then invokes the local Native
status operation. Raw JSON is parsed in memory and passed through the existing
strict allowlist before persistence. Output is local, mode 0600, under
`~/.local/state/alisa-voice/native/diagnostics/`. It cannot execute a button
press or make a MUTE state change. Stop with Ctrl-C after all six trials.

Start from the repository root:

```bash
python3 scripts/native_station_local_monitor.py --interval 0.15 --duration 1800
```

The command prints the chosen output path. Keep it open in one terminal. From
a second terminal, append only the bounded trial markers (replace `LOG` with
that exact path):

```bash
python3 scripts/native_station_local_monitor.py --mark A1-start --output LOG
python3 scripts/native_station_local_monitor.py --mark A1-noresponse --output LOG
python3 scripts/native_station_local_monitor.py --mark A1-repeat --output LOG
python3 scripts/native_station_local_monitor.py --mark A1-end --output LOG
```

Valid marker shapes are `A1..A3` / `B1..B3` plus `start`, `noresponse`,
`silence-start`, `repeat`, `mute-on`, `mute-off`, or `end`. Marker timestamps
are workstation UTC; samples include station uptime and host receipt UTC. The
monitor uses a file lock when appending markers.

## Trial protocol

Use the **same short question and speaking level** for every first attempt and
repeat. Begin each trial with a fresh Voice opening, but keep the failed first
attempt and its repeat inside that same Voice session. Ensure the physical
switch is in its normal unmuted position at each trial start. Interleave trials
to reduce order effects: `A1, B1, A2, B2, A3, B3`.

- **A:** mark `A#-start`; open Voice and ask the question once. If there is no
  response, mark `A#-noresponse`, stop speaking for 5 seconds without touching
  MUTE, mark `A#-repeat`, then repeat the exact question. Mark `A#-end` after
  the outcome is clear.
- **B:** mark `B#-start`; open Voice and ask the same question once. If there
  is no response, mark `B#-noresponse`, then mark `B#-mute-on` immediately
  before physically muting. Keep MUTE on for 5 seconds; physically unmute and
  immediately mark `B#-mute-off`. Mark `B#-repeat`, repeat the question, then
  mark `B#-end` after the outcome is clear.

Do not mute before the first failed-attempt evidence is sampled. Do not speak
while physically muted. The physical switch remains entirely operator-driven.

## Captured fields and limits

The current 0.3.12 status API can provide phase, Native Agent mode / focus,
mic-bound and mic-frame/nonzero/read-error/muted counters, uplink/downlink
counters, server-state/event counters, WebRTC/DataChannel state, audible and
rendered blocks, and NetEq counters. The sampler stores allowlisted status at
each local poll, event/counter deltas, GPIO, station uptime bounds, state
changes, and the first observed inbound-packet / rendered-or-server-audio
sample. These event observations are bounded by the sample interval and local
status-call duration; they are not server-origin timestamps.

PCM RMS/peak for VQE and Opus are captured **only if the running binary exports
`pcm_metrics`**. The preserved #21 snapshot did not. The runtime exposes
aggregate `microphone_nonzero`, `sent`/`received` and packet sample-size
counters, but not per-frame Opus payload lengths or VQE sample values in that
snapshot. Individual speech-VAD events (speech-started/stopped, commit,
transcription) are collected only if present in `event_types`; absence means
the API did not expose them, not that the server did not run VAD. These limits
are recorded rather than inferred around.

For interpretation, compare within each trial: GPIO transitions; changes in
mic-frame and nonzero counters during the five-second interval; server
speech/VAD event deltas if exposed; subsequent uplink; server text/state; first
incoming audio packet; and first audible/rendered audio. A response only after
hardware mute, with a corresponding recovery of VQE/nonzero uplink, supports a
capture/VQE-path hypothesis. A response after both A and B silence windows
with similar signal levels but a VAD event transition supports server-side
silence/VAD recovery. Neither conclusion is justified if the needed VQE/VAD
metrics are absent or sample timing is poor.

## If a separate diagnostic build is needed

Do not inject new instrumentation into the live Original Native process. Build
an isolated diagnostic variant from the same 0.3.12 source/package and use a
separate state directory/profile, while keeping the original installation
unchanged. Add bounded numeric-only counters at the post-VQE PCM tap and at
the Opus encode/decode boundaries (samples, RMS, peak, frame/packet count),
plus monotonic timestamps at server-event dispatch and first audio render.
Keep actual hardware mute gating ahead of every transmitted frame; unknown or
muted GPIO must fail closed. No payload, transcript, credentials, SDP or ICE
addresses should be persisted. This variant needs its own build review and
explicitly scheduled live run before it can answer the missing-metric
questions.
