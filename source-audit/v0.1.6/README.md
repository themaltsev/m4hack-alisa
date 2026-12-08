# M4 Native X v0.1.6 — Audio Lifecycle Diagnostics (stage 1)
Baseline: v0.1.5, ff62582. Read-only host-side experiment, no firmware installation.
Run on Ubuntu with existing SSH alias: 
`python3 source-audit/v0.1.6/lifecycle_probe.py --duration 90 > /tmp/m4-v016-lifecycle.jsonl`
Use an explicit test session, with physical mic controls respected. No audio samples, transcript, credentials or config exported. Producer audio metrics remain disabled.
Observe ALSA state, owner TID/TGID, trigger time, pointers, GPIO414, native call and phase. Unknown GPIO is not permission to capture. Stock lossy-window records are retrieved once at end; they can predate experiment and use station wall time, not host monotonic time. Polls are non-atomic and may miss short transitions. Stock chunk loss is not necessarily M4 socket loss.
Stage 2 pending: verified VQE Create/Free/SetASRMode ABI and non-invasive event-only instrumentation, with synthetic fixtures and physical mute checks. No forced restart, no mixer writes, no hooks added in stage 1. No version bump to installed binary until stage 2 is built and validated.
