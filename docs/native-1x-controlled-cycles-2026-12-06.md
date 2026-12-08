# Native 1× controlled voice cycles — 2026-12-06

## Scope and fixed configuration

Three sequential user-confirmed voice-response cycles were run under passive 5-second monitoring. No service, Native process, Quasar, firmware, network, gain, AUX control, or audio configuration was changed. No audio or transcript was recorded.

- Native package: `0.3.12`.
- Gain: runtime override absent; default `1×`.
- AUX Headphone: `on` for all corrected samples; AUX DAC `197 [77%] [3.00 dB]`.
- Native PID remained `26421` in the monitor samples.
- Route remained `alice_native_tts → ALSA default`; no route edits.
- Monitor: `native-working-monitor-1x.service`, `systemd --user`, `Restart=on-failure`; separate from the interactive shell.
- Sanitized 5-second JSONL: `~/.local/state/alisa-voice/native/monitoring/WORKING_NATIVE_1X.jsonl`.

The status service exposes cumulative counters and 5-second differences, not per-100-ms microphone samples. RMS below refers to cumulative VQE RMS in saved checkpoints or reconstructed 5-second interval RMS in the monitor. Peak is a cumulative high-water mark; an exact 5-second peak is known only when that high-water advances. Near-silence fraction is the tap's internal aggregate classification, not a speech-recognition score.

## Results

| Cycle | Owner report | Active checkpoint | Close/termination evidence |
|---|---|---|---|
| 1 (`calls=6`) | Voice answer heard | `WORKING_NATIVE_1X-cycle1-active-20261206T183609+0300.json`; active/focus=1, assistant text seen, 1,111 audible blocks, cumulative VQE RMS 16.04 / peak 236 / near-silence 98.81% | Monitor active→idle at 18:37:05 MSK. Idle status then reported `success=true`, `local_stop`, `stop_origin=voice_command`, Peer connected, no server goodbye. |
| 2 (`calls=7`) | Correct answer heard | `WORKING_NATIVE_1X-cycle2-success-20261206T185043+0300.json`; active/focus=1, assistant text seen, 99 audible blocks, cumulative VQE RMS 7.35 / peak 231 / near-silence 99.88% | Monitor active→idle at 18:51:55 MSK. `last_call` reported `success=false`, `termination=transport_failure`, Peer closed, `server_ended=false`, no server close event. Captured in `WORKING_NATIVE_1X-cycle2-idle-20261206T185631+0300.json`. The owner nevertheless confirmed hearing the correct answer. The teardown cause is therefore not attributed to the voice close command without more event-level evidence. |
| 3 (`calls=9`, owner-confirmed response) | «Синий» heard | `WORKING_NATIVE_1X-cycle3-success-20261206T185925+0300.json`; active/focus=1, assistant text seen, 26 audible blocks, cumulative VQE RMS 5.18 / peak 162 / near-silence 99.90% | Monitor active→idle at 18:59:55 MSK. `last_call` reported `success=true`, `local_stop`, `stop_origin=voice_command`, Peer connected, no server goodbye. |

### Extra unconfirmed attempt before cycle 3

The monitor observed `calls=8` connecting at 18:56:35 MSK, active at 18:56:40, then `focus_ready` dropped to 0 at 18:56:55 while the phase remained active; this sample also had 16 chat-message delta events and 259 audible-block delta. At 18:57:05 it was idle. A new call (`calls=9`) began at 18:57:45 and is the cycle whose answer the owner confirmed as «синий». The additional call is not counted as a successful response because no owner confirmation was associated with it. No audio/text content was captured, so its initiating/terminating phrase is unknown.

## Comparison to the 17:37 MSK working checkpoint

`native-readonly-checkpoint-20261206T173342+0300.json` was captured at 17:37:23 MSK, phase active, focus=1, ICE completed, DataChannel open. It reported 120,447 mic frames, VQE cumulative RMS 34.26 / peak 647 / near-silence 93.73%, 48,175 accepted uplink frames, assistant text seen and 24,747 audible blocks.

The three later confirmed responses demonstrate that voice output can be heard at the unchanged 1×/AUX-ON setup even when VQE cumulative RMS is much lower and the internal near-silence fraction is higher. These are different-duration cumulative windows and not a controlled speech-window level comparison. The 5-second log has interval RMS, but it does not retain utterance boundaries or a short-window peak unless the cumulative high-water advances.

## Cause of the 18:02:42 MSK active→idle transition

The historical monitor row at 18:02:42 MSK showed phase `active → idle`, focus `1 → 0`, while the Native PID remained present and `agent_connected=true`. A later sanitized `last_call` snapshot for that call reported `success=true`, assistant text seen, audible output, and termination `cause=local_stop`, `stop_origin=voice_command`, `server_ended=false`, Peer connected, with no server goodbye. This supports a local Native voice-command stop rather than an ICE/server disconnect or process crash. Because the transcript/audio and recognized command phrase were intentionally not retained, the evidence cannot distinguish an intentional “close chat” command from a false recognition of one.

This differs from cycle 2, whose later `last_call` reported a transport failure and closed Peer. The two idle transitions must not be conflated.

## Monitor and artifact locations

- Initial checkpoint: `~/.local/state/alisa-voice/native/checkpoints/WORKING_NATIVE_1X.json` (private mode 0600).
- Cycle active/diagnostic checkpoints: `~/.local/state/alisa-voice/native/checkpoints/WORKING_NATIVE_1X-cycle*.json` (private mode 0600).
- Corrected 5-second monitor JSONL: `~/.local/state/alisa-voice/native/monitoring/WORKING_NATIVE_1X.jsonl` (private mode 0600).
- User service is active and has `Restart=on-failure`; the collector has no Station-side service or file writes.

All observations are read-only and sanitized. No station configuration, firmware, gain, AUX, network, or service state was altered.
