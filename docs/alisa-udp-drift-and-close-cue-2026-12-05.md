# UDP playout drift and close cue investigation — 2026-12-05

## Scope and preservation

Investigation used the canonical checkout `/home/user/Projects/m4hack-alisa` (`main`). Existing user changes were preserved; this adds one standalone report and two isolated regression tests. No runtime files, environment variables, keys/salts, AES-GCM sequence state, Chromium/profile/auth, network setup, or station activation were changed. Current Bridge remained active and Native Agent remained in `chat` during the runtime read.

## Receiver source and installed artifact

Upstream source examined: [`packet_playback.c`](https://github.com/rison1337/Alisa-ChatGPT-voice-assistant/blob/main/engines/bridge/station/packet_playback.c), especially lines 67–78 and 191–234 in the file (GitHub renders the 246-line C file with wrapped line numbers).

The currently installed `/data/opt/alice-voice/packet_playback.so` on the Station and Bridge-side copy `/home/user/.local/share/alisa-voice/engines/bridge/build/packet_playback.so` have the same SHA-256:

`96c632b3b0eefe2dfeb56fcb92d878c556c38b16a019c1e1fc979a6c3412b8a8`

Both are 11,460-byte artifacts. The installed binary exposes the expected config and JSON counter strings (`jitter_ms=40`, `received`, `played`, `late`, `concealed`, `resync`, etc.); build ID is `ca868d77d111f5a7fb8105cf5f8d51de34c94db1`. This proves the two installed copies match and correspond to the packet-playback interface in the source. It does **not** prove a byte-for-byte source/build match: the binary carries no embedded source revision or compiler command, so the C algorithm comparison remains source-based rather than a reproducible-build proof.

Source behavior relevant to the hypothesis:

- First authenticated packet sets `expected=seq` and `due=now+40 ms`.
- A sender more than six frames ahead (`seq - expected > 6`) clears the ring and resynchronizes. There is no corresponding branch when the sender falls behind.
- Insertion classifies `seq < expected` as `late` and discards it; a frame at the due point is decoded only when its sequence equals `expected`, otherwise Opus PLC is requested and `concealed` increments.
- Each playout advances `expected` and `due` by a fixed 20 ms. If the worker itself wakes over 80 ms late, it skips expected/deadline slots and resets ALSA; that is a separate receiver-scheduling recovery, not sender-clock recovery.

Thus the suggested mechanism is real in the referenced source: sufficiently slow/stalled sender progression can leave later packets behind `expected`, where they are dropped and PLC continues. This is a plausible defect mechanism, not yet proof that it caused the reported multi-cycle degradation.

## Live counters (read-only)

The live service was `active` (MainPID 1384931, `NRestarts=0`); `voice.py` was `running`, last action `open`; Native Agent reported `mode=chat`, `focus_ready=1`. Transport was `udp`.

Across a 4.10-second read-only sample:

| Counter | Start → end | Delta |
| --- | ---: | ---: |
| Sender sequence | 90,516 → 90,721 | +205 (~49.97 frames/s) |
| Receiver received | 90,475 → 90,678 | +203 (~49.49/s) |
| Receiver played | 90,510 → 90,712 | +202 (~49.24/s) |
| Receiver late | 57,722 → 57,925 | +203 |
| Receiver concealed | 57,757 → 57,959 | +202 |
| Resync | 0 → 0 | 0 |
| Bridge queue overruns / sender sequence gaps | 10/10 → 10/10 | 0/0 |

This short window is concerning: every newly received packet was counted late and each playout was concealed, while the sender advanced at about 50 fps and no new Bridge queue gaps were recorded. It is consistent with the proposed stale-sequence/PLC mode. The counters do not expose receiver `expected`, each packet's monotonic arrival time, or `due`; therefore they do not establish the exact expected-vs-sender offset or playout-deadline error. The long-running accumulated counters are not a substitute for a per-window baseline.

## Isolated gradual-lag reproduction

Added [test_udp_receiver_drift_model.py](../tests/test_udp_receiver_drift_model.py), a deterministic source-level model of the fixed 20 ms deadline and late-frame rules. It uses no socket, audio device, wall-clock wait, key, or sequence reset.

- Nominal sender (20.000 ms/frame, 12,000 simulated frames): 12,000 accepted, 0 late, 0 concealed.
- Sender slowed by only 0.5% (20.100 ms/frame): first 400 packets accepted; the remaining 11,600 were late, with 11,657 PLC/concealed playouts over the simulated run. Every subsequent 1,000-frame window accepted zero new packets.

This reproduces the hypothesized failure in the source model. It does not execute the installed `.so` and must not be represented as a live audio test.

## Close lifecycle and delayed cue

Read-only inspection of the installed `voice.py` and `mode_cue.py` found:

- `was_active` is derived from `native_chat_mode` or `dedicated_browser_uses_microphone()`; it is **not** based on Chromium process existence. A persistent Chromium alone should therefore not qualify as an active Voice session under this source.
- `play_closed()` is called only when `was_active` and Voice teardown `confirmed` are both true. Success increments `close_cues`; exceptions populate `cue_error`. Current status had `close_cues=7` and no `cue_error` field/value.
- `mode_cue.py` synthesizes about 320 ms of descending tones and invokes `pacat` with a three-second process timeout. The caller sets a two-second `quiet_until` before calling the cue, but awaits `play_closed()` immediately; `quiet_until` gates incoming control actions and is not itself an explicit two-second cue sleep.

No timestamped close-event/cue-start/cue-end telemetry is retained in the current status, so the reported 3–4 second post-close sound cannot be attributed conclusively to this cue. It could be delayed device playback/queueing or another audio source. No cue timing change was made without an observed event trace.

## Transport A/B and live-cycle boundary

The requested `ALICE_PLAYBACK_TRANSPORT=ssh` comparison was **not** run. During inspection Voice was actively in `chat`; switching transport or restarting the Bridge then would interrupt the currently working activation and invalidate the preservation requirement. No transport environment, UDP sequence, AES-GCM key, or salt was changed. The service remains on UDP.

Added a ten-iteration mock regression to [test_close_teardown.py](../tests/test_close_teardown.py). It reuses one fake browser object, confirms ten sequential CLOSE teardowns with no reload, and verifies the same persistent browser object remains. This is a controller regression test, not ten real Voice sessions. Real ten-cycle acceptance and SSH-vs-UDP A/B need a safe idle window; preserve the existing voice session until then.

## Verification and remaining work

- `test_udp_receiver_drift_model.py`: 2 tests passed.
- `test_close_teardown.py` against the currently installed `browser_native_control.py` (method extraction + mocks): 4 tests passed, including ten sequential mock cycles.
- `git diff --check`: passed.
- No runtime edits/restarts, live close/open cycles, test audio, or transport changes were performed.

Next safe diagnostic capture should log monotonic sender packet sequence/arrival time, receiver `expected`/`due` and per-window counters around the next naturally performed Voice cycles, plus timestamps for `was_active`, teardown confirmation, `play_closed` invocation/completion, and any `cue_error`. Do not reset sequence while reusing the AES-GCM key/salt. Once the active Voice session is idle, perform a reversible, measured SSH-vs-UDP comparison while keeping Chromium/profile/auth and station activation untouched; record the original transport and restore it after the comparison.

## Owner-authorized SSH transport trial — follow-up 2026-12-05

The initial "not run" status above was superseded after the owner explicitly authorized closing the current Voice session and switching transports.

### Rollback and runtime change

- Before the change, the exact user unit and `voice.py` source were saved under `/home/user/.local/state/alisa-voice/bridge/rollback/udp-before-ssh-20261205T190341Z/` (directory mode `0700`, files mode `0600`). Unit backup SHA-256: `5282c9b01b0b5e42c1ffca4266728e63255e63518d3563f450582625055c4d8e`; original `voice.py`: `17487e10a979cd0de31c819023065139b7bd5e8442f960a08526ef8c47bf155c`.
- Current `/home/user/.config/systemd/user/alisa-bridge.service` has only `ALICE_PLAYBACK_TRANSPORT=ssh` changed; the backup is the direct rollback source. No station playback binary, UDP receiver, key/salt, packet sequence, SSH/network config, or browser profile was changed.
- Current `voice.py` wraps `play_closed()` with `time.time_ns()` and `time.monotonic_ns()` start/end events. It writes `source=close_cue`, `phase=start|end`, `duration_ms`, success/error type, `was_active`, and teardown confirmation to the already-continuous `bridge-diagnostics.jsonl`; status also keeps the latest cue timing. Portable delta: [bridge-close-cue-timing.patch](../patches/alisa-voice/bridge-close-cue-timing.patch). No real CLOSE has occurred since this instrumentation was loaded, so the new cue timing record has not yet been exercised by a live cycle.

The first instrumented start exposed a malformed `release.get(confirmed)` expression and produced one automatic unit restart. The original backed-up `voice.py` was restored, instrumentation reapplied, and its syntax and quoted `release.get('confirmed')` condition verified before the next restart. Current unit is active/running with `NRestarts=0`; Voice helper remains running. This correction and restart are recorded so the transient failure is not mistaken for stable SSH performance.

### Readiness and preliminary transport comparison

- Voice was closed to Native Agent `idle`/`focus_ready=0` before switching. After restart, `playback_transport=ssh`, SSH playback ACKs were arriving, and the station playback worker was active.
- Chromium is connected via Native Messaging on workspace `3`; it uses the existing `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`. A post-restart inspection returned `login=false`, `verification=false`, visible Voice control, and `conversation_matches_saved=true`. The browser process itself restarted with the Bridge, but the profile/authenticated session and saved conversation were retained.
- Continuous diagnostics remained enabled and `bridge-diagnostics.jsonl` continued growing/rotating. Voice is left idle and ready for the owner's ten real open/close cycles.
- A clean 11.2-second SSH idle window kept one Bridge PID throughout. It sent about 555 20-ms PCM blocks; `playback_ack_ms` was 74.2 ms at the end, maximum 474.9 ms; queue depth reached the 120-ms cap; queue overruns/sequence gaps rose by 6 and underruns by 1. Event-loop lag and monitor-gap maxima reached 390.9/401.7 ms in the window. The sampled full service tree averaged 85.3% CPU, with Chromium render processes dominating; this includes persistent Chromium and a startup/recovery period, so it is not an isolated transport CPU comparison.
- Later idle status on the same SSH unit reported cumulative `playback_queue_overruns=185`, `playback_sender_sequence_gaps=185`, and `playback_underruns=38`; current queue depth was 0, latest ACK 54.7 ms, maximum ACK 612.4 ms. This confirms intermittent transport/queue stress is continuing despite an empty queue at the instant of the read.
- UDP baseline while Voice was open had ~50 sender frames/s but 203 late packets and 202 concealed playouts over 4.1 s; no Bridge queue gaps accrued in that particular interval. Earlier pre-switch UDP snapshot had 12 total queue overruns/sequence gaps and event-loop/monitor-gap maxima 271.4/289.0 ms. Voice close speed after the SSH change is still unmeasured: no live cycle was performed after restart, by owner instruction.

These are preliminary technical counters, not a sound-quality verdict: the SSH measurement carried idle/near-silent PCM, and its queue/underrun/latency spikes mean stability is **not yet demonstrated**. SSH remains selected (no automatic rollback); the owner will run ten actual Voice cycles. Afterward compare per-window audio/ACK/CPU/queue/drop metrics and the newly timestamped cue events, then decide whether SSH stays or the saved UDP unit is restored.

## Owner's ten real SSH voice cycles — 2026-12-05

The owner completed ten real OPEN/CLOSE cycles after the transport change: cycles 1–5 while waiting for the close cue, cycles 6–10 without waiting. The user reported all ten successful, with no audible distortion or loss of sound. This log review is read-only; SSH remains selected, and no service, browser, profile, credential, network, sequence, or receiver state was changed.

### Window and per-cycle behavior

- The ten command pairs span **2026-12-05 19:30:27.848–19:34:56.543 UTC** (22:30:27.848–22:34:56.543 MSK). OPEN activation completed in **2.071–2.486 s**, mean approximately **2.150 s**.
- For the first five cycles, a close-cue start event was logged in all five. Cue start lag from CLOSE receipt was **0.454–4.802 s** (mean **3.831 s**); cue execution itself took **0.369–0.391 s** (mean **0.378 s**) and all five reported success.
- In the five cycles where the owner did not wait for the cue, cue starts were logged in cycles 6, 7, and 10 at **0.426 s, 4.707 s, and 0.666 s** after CLOSE respectively. Cycles 8 and 9 have no cue event. Those three cue executions took **0.380 s, 0.394 s, and 0.375 s**. No `cue_error` was present in the observed status. The absent events are not interpreted as zero delay or successful playback; the instrumentation only records an invocation when the close path calls the cue.
- There is no overlapping OPEN/CLOSE command pair in the window; OPEN commands are serialized after the previous CLOSE. For cycles with cue events, their end preceded the next OPEN where a next OPEN existed. Cycle 9's first CLOSE result was unconfirmed; the following OPEN preflight confirmed teardown before activating the next Voice session.
- Teardown confirmation was not uniformly immediate: cycles 1, 3, 4, and 5 had an initial native CLOSE result marked unconfirmed and a later control-client confirmation after about **4.98–5.17 s**; cycle 2 confirmed in **0.846 s**. In cycles 6–10, cycle 6 confirmed in **0.807 s**, cycle 7 required a later confirmation at **5.101 s**, cycle 8 confirmed in **0.031 s**, cycle 9 was confirmed by the next OPEN preflight, and cycle 10 confirmed in **1.041 s**. This is telemetry worth retaining even though the owner reports all ten user-visible cycles succeeded.

### Audio, queues, timing, and CPU

- WebRTC telemetry recorded **zero lost packets** in every observed cycle. Concealed samples were nonzero in several cycles (per-cycle maxima 0–1,800 samples), so this counter alone does not prove that no concealment occurred. Energy-derived decoded RMS estimates were nonzero in 7 of 10 cycles; three cycles had no positive energy delta in their sampled WebRTC rows.
- SSH-mode `bridge_sample` rows contain **zero playback PCM samples** throughout this window (`sample_count=0`), and no speaker-monitor RMS was recorded. The logger therefore cannot provide a measured PCM-output RMS comparison for these real sessions. WebRTC energy estimates are not a substitute for speaker-output RMS.
- Across 263 diagnostic samples, playback queue depth peaked at **120 ms**; queue overruns/sequence gaps each increased by **179** during the window, while stale-drop delta was **0**. These cumulative queue counters show transport/queue stress despite the owner's report that the sound remained clean. The instantaneous queue depth frequently returned to zero.
- ACK latency and underrun counters are absent from the time-series `bridge_sample` rows. The `state.json` values are service-lifetime snapshots and include activity outside this four-and-a-half-minute test window; they cannot be attributed to these ten cycles. Consequently, no valid per-window ACK-latency or underrun count can be reported from the retained log series.
- Sampled service-tree CPU averaged **64.23%**, p95 **150.37%**, maximum **217.07%** (process-tree percentages can exceed 100% across cores). Mean contributors were Chromium **45.11%**, Python **16.72%**, SSH **1.34%**, and `pacat` **1.06%**. Chromium, not the SSH process, dominated the sampled CPU. Event-loop lag and playback-monitor-gap maxima were **390.9 ms** and **401.7 ms** respectively, but these were already historical maxima before the owner’s window; the window showed no increase in the lag-event or monitor-gap event counters. They are not evidence that these maxima were caused by the ten cycles.

### Comparison with the observed UDP baseline

The earlier UDP Voice-open sample lasted about **4.1 s** at approximately **50 sender frames/s**: 203 packets arrived, 203 were classified late, and 202 playouts were concealed, while receiver resync stayed at zero and no Bridge queue gaps accrued in that short interval. In the ten SSH cycles, the owner heard no distortion or dropout and WebRTC reported zero packet loss, but SSH still accumulated 179 Bridge queue gaps/overruns across the full window. The two captures use different counters and durations; they do not establish a controlled quantitative A/B for acoustic quality or ACK latency. The UDP sample documents late/PLC behavior in its interval, while the SSH user report and WebRTC packet-loss counter are favorable but do not erase the SSH queue-drop and missing-PCM/ACK instrumentation limitations.

**Decision/status:** retain **SSH** as the primary playback transport per the owner's instruction. Do not automatically restore UDP. The UDP receiver remains unmodified; no sequence was reset and no AES-GCM key/salt was reused with a reset sequence. The user may continue the planned listening comparison; use the documented gaps (PCM RMS and per-window ACK/underrun series) when interpreting results.
