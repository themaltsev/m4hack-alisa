# Native Microphone Initialization Fix — experimental patch design

Status: **source-gated design; no installable code diff yet**. This document
keeps the proposed experiment separate from Original Native and the saved M4
Native. It is not approval to install or run a modified build.

## Evidence checkpoint

- The Original Native success control remains `calls=21`, captured at
  2026-12-07 13:49:12 MSK in
  `~/.local/state/alisa-voice/native/diagnostics/mute-repro-last-call-20261207.json`.
- The station-local A/B collector produced 10,105 samples over 1,799.46 s at a
  180 ms median cadence (170–200 ms observed). It ran from 14:00:11 to 14:30:10
  MSK and exited normally.
- All samples belong to the same already-active call (`calls=26`), with GPIO
  414 reported `1`, phase `active`, Native mode `chat`, focus ready, and server
  state `listening`. There are **no A/B markers, no GPIO transition, and no
  calls transition**. Therefore this file is not an A/B experiment and cannot
  distinguish capture/VQE recovery from server VAD recovery.
- Aggregate deltas in this call: 245,379 microphone frames / 98,084 nonzero;
  98,147 sent and rendered frames; zero mic read errors, `muted_frames`, or
  rejected uplink frames. There are 1,024 `chat_message_delta` events. These
  are whole-call/cumulative observations, not utterance-window measurements.
- The sampler exported no PCM metrics (`pcm_metrics` was absent). Its first
  observed audio flags are not usable as an utterance onset because sampling
  started inside an active call.
- The previous report describes `mute_gpio.so` as a preload shim that redirects
  a static mute-switch listing; on Mini 2 the listing itself does not follow
  the physical button. The button path is reported to mute in `maind` ahead of
  VQE. This is inherited investigation context, **not re-verified against the
  installed binaries in this continuation**.
- Local project inventory contains the status collector and historical notes,
  but no Native/VQE tap/Native Agent/mute_gpio implementation source or source
  package. A read-only SSH attempt through `ubuntu24` failed with
  `No route to host` for station `10.77.0.97:2222`. No further remote action was
  taken. The project's current dirty worktree predates this design; existing
  modifications were left untouched.

## What the physical toggle could reset

The observation that a physical toggle restores a live conversation is
consistent with more than one mechanism. If the reported signal path is
accurate, the hardware mute changes the samples reaching `maind`/VQE. A
mute/unmute cycle can therefore:

1. force the capture producer or VQE consumer to observe a discontinuity and
   re-prime its internal state;
2. drain stale samples from an upstream capture/ring buffer while the gate is
   closed, then expose fresh samples on reopen;
3. create a sufficiently long all-zero uplink interval for server-side VAD to
   close/reset an input turn, after which the repeated phrase is recognized;
4. coincide with a focus/capture lifecycle event in Native Agent.

Current logs do not establish which event occurs. In particular, successful
calls and `microphone_nonzero > 0` do not prove that the *relevant utterance*
reached the VQE output or was committed by server VAD.

## Independent experiment variants

Each variant must be built and accepted alone, from the exact same 0.3.12
baseline and into its own binary/state directory. Default selection is
`original`; only one `fix=A|B|C|D` may be active. A build manifest records source
revision, patch digest, binary digest and selected fix. Switching variants is
an operator-controlled process restart/profile selection, never an in-session
GPIO/MUTE action. Original and saved M4 files remain read-only inputs.

### FIX A — initial digital-silence priming

At session startup only, after the outgoing audio track is valid, submit 500 ms
as the initial experiment (configurable maximum 1,000 ms) of digital zero PCM
through the ordinary audio source/encoder path. Maintain the same sample rate,
channel count, frame size and monotonically advancing media/RTP timestamp as
real audio; do not fabricate timestamp jumps or inject packets below the
encoder. The physical mute gate remains authoritative: while hardware-muted or
GPIO state is unknown, transmit no audio frames. Start user capture immediately
after the priming window; do not clip the first utterance. This tests startup
VAD priming but does not justify adding silence after speech or on turn end.

### FIX B — clear capture FIFO before first uplink

Only after identifying the Native-owned capture queue, discard queued samples
older than the current capture epoch at the session boundary, before the first
speech frame is sent. Never flush the physical-device driver queue globally,
never drop samples once speech capture has started, and expose discarded-frame
count plus monotonic timing for diagnosis. This is only applicable if the
source confirms a stale queue and ownership/lifetime rules.

### FIX C — recover the Native-owned capture path

Do not reopen `maind`, alter `mute_gpio`, write GPIO, or emulate a physical
button. If traces prove Native's own source/consumer is unready or stalled,
stop only that Native-owned capture handle, release its callbacks/buffers,
reopen it once, wait for a valid PCM frame, then resume uplink. Abort recovery
on hardware-muted/unknown state and preserve the original hardware gate. Add a
cooldown and a one-retry ceiling; do not silently loop or restart station
audio services. This variant is blocked until source confirms handle ownership
and a safe reopen API.

### FIX D — gate cue and upload on readiness

Make opening a sequence of explicit states:

`DIALOG focus acquired → audio source bound → first valid capture frame → uplink
started → opening cue played`.

If the hardware gate is muted/unknown, remain waiting and do not play the cue.
Readiness is a valid, current-epoch capture frame (including a legitimate zero
frame), not merely a bound socket or `focus_ready`. Preserve the first user
speech frame; the cue must not block or consume the capture queue. Timeout
fails visibly and releases only resources acquired by this Native session.

## Required implementation probes before producing a code patch

Obtain a read-only source/package snapshot from the station or build archive,
then identify and trace:

1. the Native session-open and audio track creation/encoding call sites and
   timestamp clock (FIX A/D);
2. capture queue type, producer/consumer thread, locking and epoch/reset
   semantics (FIX B/C);
3. VQE tap location and whether its RMS/peak and frame counters are pre- or
   post-hardware-gate (instrumentation only; no payload logging);
4. Native Agent DIALOG-focus acquisition/release callbacks and opening-cue
   trigger (FIX D);
5. exact `mute_gpio.so` and `maind` boundary to prove hardware mute stays
   fail-closed and untouched.

Until those symbols and lifecycle edges are confirmed, hand-written hunks
against guessed files would be speculative and unsafe. Therefore this is a
design/patch specification rather than an installable `.patch` file.

## Acceptance sequence

For each of Original, saved M4, and each individual FIX variant, run 10
operator-driven opens/responses. Capture per-frame post-VQE PCM RMS/peak,
capture epoch/frame count, encoded-frame count and RTP timestamp, GPIO read
state (read-only), focus/capture/uplink/cue timestamps, server event dispatch
timestamps, first incoming audio and user-observed response latency. Do not
persist audio, transcript, credentials, SDP or ICE addresses. Report all ten
outcomes; success requires 10/10 answers, no physical MUTE cycling, median
latency ≤3 s after utterance end, no initial-frame loss, and verified hardware
MUTE plus normal Alice operation. A VQE improvement requires signal recovery
at the VQE output without a corresponding server-state-only explanation; a
server VAD reset requires matching uplink-level behavior with a server-side
state/event transition. If server event timestamps are not exposed, do not
claim that distinction.

No build, installation, runtime switch, or test run was performed while
preparing this design.
