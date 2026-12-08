# M4 Native X v0.1.4 — Capture Pipeline Diagnostics (source candidate)

Base: v0.1.3 source snapshot at 1cb2abc. This is an overlay, not a standalone build. Copy source-audit/v0.1.4/voice_call.hpp into the matching full v0.1.3 tree after checking compatibility. No compilation or installation performed.

Changes: raw socket cumulative sample/byte/power/peak counters, empty reads (including normal EAGAIN), odd lengths, queue high-water and discarded samples, zero-padding and input-block counters. These observe the socket receiver, not the actual Quasar VQE hook. No raw PCM storage. No changes to MUTE, audio routing, encoder settings, or queue policy.

Separate v014 scripts remove premature index reset in AWK BEGIN; use monotonic capture timestamps directly for uptime (verify clock domain); emit capture_pipeline records. Extend event type recognition to protocol_type; regex extraction still requires actual serialized event-order verification. Do not equate missing event with absent VAD.

nonzero = output audio blocks; microphone_nonzero = nonzero input blocks, not speech detection.

Acceptance: compile ARMhf against original toolchain; replay sanitized status snapshots twice with cursor propagation, verify no duplicates and correct event extraction and timestamp mapping. Check collector/uploader paths. Capture same spoken phrase before and after physical MUTE; compare counter deltas, PCM levels, server events and RTP/RTCP. Do not bypass physical mute. Upstream VQE hook source absent. Root cause not established.
