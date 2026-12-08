# Alisa remediation status (2026-12-05)

## Scope and preserved state

Working checkout: `/home/user/Projects/m4hack-alisa`, `main`. The checkout already contained an edited `README.md` and untracked documentation, patches, and a user service unit before this remediation. Those files were not overwritten or staged. No commit or push was made. Network, SSH configuration, station firmware, credentials, cookies, and browser profile contents were not modified or read.

The Ubuntu24 user service was active and Native Agent was IDLE before applying the CLOSE change. The Bridge counters and metrics below were read before restart; the Bridge restart reset in-memory counters. A backup of the installed `browser_native_control.py` was made on the host before replacing it.

## 1. CLOSE lifecycle

### Confirmed cause

Installed `Browser.end_voice()` had two consecutive 5-second wait windows, a second hangup click, and then a `Page.navigate` fallback followed by a further wait of up to 8 seconds. This is the source of the 12–13 second close path. The old collected records saved only final observations. A later live OPEN→CLOSE reproduction established the missing signal: the Voice UI ended and microphone capture was released, but Bridge-tracked WebRTC peers stayed open (`peer_count=2`), so the all-signals confirmation could not pass. Native Agent correctly retained CHAT focus rather than marking the session idle. The old logs alone did not show this ordering; it was proven by the live reproduction.

### Change

`Browser.end_voice()` now clicks the visible Voice end control once, waits up to 550 ms for the application Voice UI to end, then closes only Bridge-tracked PeerConnections still open and stops their audio tracks. It polls for independent UI, WebRTC and OS microphone-release confirmation; it never navigates/reloads the tab. If any signal is unconfirmed, it returns `confirmed=false`; `voice.py` retains focus and does not transition the Bridge to IDLE. The per-peer sender/receiver track states and active/closed counts are retained in the close diagnostic record.

Portable patches: [bridge-close-fast-teardown.patch](../patches/alisa-voice/bridge-close-fast-teardown.patch) removes the 12–13 second timeout/reload path; [bridge-close-peer-connections.patch](../patches/alisa-voice/bridge-close-peer-connections.patch) adds the lifecycle-bound peer teardown and persisted diagnostics.

Mock test: [test_close_teardown.py](../tests/test_close_teardown.py).

### Verification

- Three mock tests passed against the patched installed source: already-idle immediate confirmation; UI/mic end followed by tracked PeerConnection close; and still-active UI failing closed without peer close or reload.
- Live Bridge test after Chromium recovery: `OPEN` at 21:27:59.160 MSK succeeded in 2,307 ms. `CLOSE` completed at 21:28:00.142 MSK; measured close lifecycle/capture release was 424.9 ms. Final record: UI ended, capture released, WebRTC ended, `active_peer_count=0`, `closed_peer_count=2`, one remaining peer explicitly closed, `tab_reloaded=false`; Native Agent mode `idle`, focus ready 0, focus releases 1. An earlier live run also confirmed UI/WebRTC/capture teardown in 623.6 ms, without reload.
- Runtime Python syntax checks, `git diff --check`, and a dry-run apply of the supplemental lifecycle patch passed.
- Installed host source backups retained as `browser_native_control.py.pre-fast-close-20261205T205600+0300.bak` and `browser_native_control.py.pre-fast-close-idle-20261205T210501+0300.bak`.
- The Bridge was restarted after the runtime change and returned to `active (running)`; Bridge and Native Agent returned to idle before the acceptance run.
- The original user-reported close delay is eliminated for the reproduced path; live close was below 1 second. This verifies teardown, not speech/audio quality.

## 2. UDP playout

### Sender facts and read-only test

The installed `PacketEncoder` emits fixed 20 ms frames (3840-byte stereo S16LE) and a 16-byte authenticated header: `AVP1` magic, 8-byte per-stream salt, and a 32-bit monotonically increasing big-endian sequence. It contains **no sender timestamp/PTS**. Sequence gaps are expected when the bounded Bridge queue drops a frame; they do not themselves establish receiver clock drift.

[test_udp_packet_clock_contract.py](../tests/test_udp_packet_clock_contract.py) passed against the installed sender and opens no socket. The station directory contains the receiver `.so` but no receiver source; the M4Hack checkout also has no `packet_playback` C source. Binary strings confirm `clock_gettime`, `poll`, fixed `jitter_ms=40`, and the late/concealed/resync counters, but are insufficient to establish the receiver's deadline algorithm or safely patch it.

### Evidence and conclusion

The last pre-restart sample (about 20:43 MSK) reported `received=66,324`, `played=66,644`, `late=6,125`, `concealed=6,446`, `invalid=0`, `duplicate=0`, `resync=0`; the current window was about 9 late and 9 concealed frames/s (roughly 18% of received frames), not a verified near-100% current-window rate. Bridge-side queue overrun/sequence-gap counts were 246, stale/socket-blocked drops were 0, queue max was 120 ms. This does not justify enlarging the buffer.

The `drift_ppm_est` is a coarse rate estimate from `played` counter deltas over a 30-second window. At 50 frames/s, a one-frame count difference over 30 seconds already represents about 667 ppm; observed values near 1,000–1,600 ppm are only a few frames of quantization and are not proof of stable physical clock drift. The transport is one continuous Bridge/receiver stream across Voice opens, so there is no evidence that resetting its playout clock per chat is required.

**No receiver patch was made.** The sender has no PTS, but the available evidence does not establish that timestamp omission is the defect; without receiver source, sequence/deadline code and state cannot be safely changed. Next useful evidence is a receiver-source/build artifact or a controlled stream capture with monotonic packet-arrival and playout-deadline traces. Do not increase jitter/buffer or restart station processes based on these counters alone.

## 3. Event loop

### Function-level metrics

Before restart, the diagnostics recorded maximum event-loop lag `2,455.8 ms` and playback-monitor gap `2,474.4 ms`, with 11 and 15 events respectively. In function samples, `MicrophoneTransport.read.service` averaged about `0.03 ms` CPU (max `0.15 ms`); Opus decode max was about `0.12 ms`; packet encode max about `0.29 ms`; speech gain max about `2.18 ms`; UDP send max about `0.16 ms`. `sync_subprocess_pactl` was the slowest identified synchronous operation at about `8–12 ms` wall, under `0.7 ms` CPU. The measured microphone `.await` wall time is ordinary paced input waiting, not CPU service time.

These samples rule out the instrumented media transforms and `pactl` call as a direct 1.36–2.46 second blocker. The event-loop timer and playback-monitor gap co-occurring at multi-second scale are consistent with a whole-loop/process scheduling pause or an uninstrumented blocking section. The collected profiler has no stack capture at the stall and no per-stall scheduler/GIL attribution, so it cannot distinguish OS descheduling from an uninstrumented synchronous callback. There is no confirmed single culprit to patch. No scheduling priority, OS settings, or unrelated process was changed.

**Stage remains diagnostic, not repaired.** A targeted trace should capture asyncio slow callbacks/task stacks and process/thread CPU/scheduler deltas at the moment a >100 ms lag is detected. Avoid changing priority or buffer sizes until that trace identifies an actionable owner.

## 4. Chromium / Native Messaging / X11

### Confirmed cause and change

The active GNOME/Xorg session is `DISPLAY=:2`; the initial service unit hard-coded `DISPLAY=:0`, so `Browser.start_display()` reported `Visible X11 display authorization is unavailable`. The path `/run/user/1000/gdm/Xauthority` is absent, but that absence by itself is not a blocker for the same Unix user: `xdpyinfo -display :2` succeeds when `XAUTHORITY` is unset, and the user process can read the EWMH window list on `:2`. No X11 access control was weakened.

The first surgical unit update removed the hard-coded `:0` and Xauthority-path overrides. That exposed a second, code-confirmed failure: `start_display()` only consulted `ALISA_BROWSER_DISPLAY`; when that variable was absent it launched its fallback Xvfb at `:93`, while `browser_workspace` searched the GNOME display `:2`. The resulting `chromium_window_not_found_on_desktop` was therefore a cross-display mismatch, not a Native Messaging or profile-lock error.

The follow-up patch [bridge-managed-visible-display.patch](../patches/alisa-voice/bridge-managed-visible-display.patch) makes the Bridge use the active session `DISPLAY`/`XAUTHORITY` when explicit ALISA overrides are absent. If the authority file is missing but the session probe succeeds, it removes `XAUTHORITY` from the child Chromium environment rather than passing the string `None`. This keeps the browser visible in the real GNOME session and prevents the Xvfb fallback for this graphical-session service. The existing profile remains `/home/user/.local/state/alisa-voice-chromium/bridge/runtime/browser-profile`; no profile files or cookies were read, copied, or changed.

### Verification and current status

- Same-user `xdpyinfo` on `:2` passed both with the missing XAUTHORITY path and with XAUTHORITY unset.
- The display-selection mock test passed; the CLOSE tests (3) and UDP packet-contract test (1) also pass. Runtime Python syntax checks and dry-run application of the Bridge and unit patches passed.
- The active user unit now inherits the session's current `DISPLAY=:2`; its earlier environment backup is retained.
- After restart, the Bridge-managed Chromium was observed on the desktop at workspace 2 with Native Messaging bidirectional and the saved chat tab matching. The live Voice OPEN/CLOSE acceptance test used this Bridge browser, not an isolated OpenClaw browser.
- Chromium processes belonging to the desktop and OpenClaw were not killed, adopted, or repurposed; the isolated OpenClaw browser was not used as a Bridge substitute.

## Current outcome

- **Stage 1 complete for the reproduced lifecycle defect:** confirmed stale tracked PeerConnections after Voice UI/mic shutdown; explicit bounded teardown; mock tests plus two live OPEN/CLOSE checks passed; latest close 424.9 ms, no reload, all tracked PCs closed and Native Agent IDLE.
- **Stage 2 diagnostic only:** no defensible receiver-clock root cause or source is available. No buffer or clock change was made. Preserve the receiver-source/monotonic-deadline trace as follow-up evidence.
- **Stage 3 diagnostic only:** current metrics exclude measured media transforms and `pactl` as the multi-second culprit, but do not distinguish an uninstrumented blocker from process/OS scheduling. No speculative scheduler/source change was made.
- **Stage 4 restored and live-verified:** Bridge-managed Chromium uses existing profile on active `DISPLAY=:2`; Native Messaging is connected; user-session X11 access works without weakening ACLs; saved chat tab and real Voice open/close were verified. No isolated browser substitution, auth/profile migration, or network/SSH change.

### Follow-up checks after restart (21:00–21:02 MSK)

- In 100 fresh one-second Bridge diagnostic samples with Voice idle, event-loop lag max was 6.4 ms and playback-monitor gap max 36.9 ms. The 30-second `played_fps` estimate varied from about 50.02 to 50.06 fps (roughly 390–1,157 ppm), while the latest windows had zero late/concealed frames. This reinforces that the short-window ppm estimate is not sufficient to claim clock drift as the cause; this was an idle/no-Voice sample, not an audio acceptance test.
- To remove the proven static display mismatch without weakening X11 authentication, the active user unit no longer hard-codes `DISPLAY=:0` or an Xauthority file path. It now inherits the user-session `DISPLAY`/`XAUTHORITY` values (currently `:2` and the session's configured path). A timestamped backup was retained as `alisa-bridge.service.pre-session-x11-env-20261205T210200+0300.bak`; `systemctl --user daemon-reload` succeeded and the then-running Bridge stayed active (PID 1362826, `NRestarts=0`). After the second CLOSE-source update, the service was restarted at 21:05:08 MSK with the inherited environment; its process now sees `DISPLAY=:2`, the same existing profile path, and the Xauthority path inherited from the user session. The Xauthority file itself remains absent, so the browser still cannot attach.
- Portable unit correction: [bridge-session-x11-env.patch](../patches/alisa-voice/bridge-session-x11-env.patch). The pre-existing `systemd/alisa-bridge.service` working-copy file was left untouched.


### Final ordered-operation and runtime check

`voice.py` serializes complete `execute()` OPEN/CLOSE actions under one `serial` lock. CLOSE cancels an outstanding OPEN task and awaits its completion before taking the lock; OPEN preflight calls `end_voice()` and aborts unless teardown is confirmed. Browser/CDP operations additionally use `browser_lifecycle`. The observed runs had no OPEN before the previous CLOSE confirmation, and code ordering now enforces that invariant.

The `voice.py` `serial` lock and `browser_lifecycle` lock remain in place; OPEN preflight still aborts unless prior CLOSE is confirmed. The 21:27 live OPEN was followed by CLOSE only after OPEN returned; CLOSE was confirmed before Agent IDLE. No OPEN/CLOSE overlap was present in the observed test. No cookies or credentials were read or changed.
