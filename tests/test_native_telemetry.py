import unittest

from scripts.alisa_native_telemetry import cpu_delta, sanitize_status, session_transition


class NativeTelemetryTests(unittest.TestCase):
    def test_sanitizer_keeps_metrics_and_drops_personal_or_secret_fields(self):
        raw = {
            "phase": "active",
            "open_source": "voice_command",
            "session_token": "secret-token",
            "transcript": "private words",
            "native": {
                "microphone_frames": 42,
                "nonzero": 39,
                "audio_rms": 0.9,
                "cookie": "secret-cookie",
                "neteq": {"late_packets": 3, "candidate": "secret"},
                "packet_sample_sizes": [[960, 12], ["private", 99], [441, 7]],
                "event_types": {"thinking_update": 2, "chat_message_delta": 4,
                                "private_event": "private"},
                "pcm_levels": {"uplink_samples": 320, "uplink_rms": 125.5,
                               "uplink_peak": 900, "transcript": "private"},
                "termination": {"cause": "server_event", "terminal_event": "goodbye",
                                "stop_origin": "none", "server_ended": True,
                                "error_code": "voice_session_ended", "private": "text"},
                "pcm_metrics": {
                    "live_vqe": {
                        "vqe_output": {"samples": 160, "frames": 1, "rms": 120.5,
                                       "peak": 300, "dc_offset": -1.5,
                                       "clipped_samples": 0, "silence_fraction": 0.1,
                                       "frame_rms_p10_proxy": 3.0, "audio": "private"},
                    },
                    "synthetic_pcm_probe": {
                        "opus_input": {"samples": 320, "rms": 500, "peak": 1000},
                    },
                    "neteq_output": {"samples": 1920, "rms": 0, "peak": 0},
                    "transcript": "private words",
                },
                "microphone_continuity": {
                    "datagrams": 4, "samples": 640, "bad_datagrams": 0,
                    "recv_gaps_over_25ms": 1, "max_recv_gap_us": 31000,
                    "packet_sample_counts": {"160": 4}, "payload": "audio"},
                "outbound_rtp": {"attempts": 2, "accepted": 2,
                                 "timestamp_step_errors": 0, "last_timestamp": 1920,
                                 "expected_timestamp_step": 960, "sdp": "private"},
                "test_phrase_capture": {"armed": False, "ready": True,
                                        "failed": False, "samples_written": 48000,
                                        "path": "/private/audio.pcm"},
            },
            "last_call": {
                "connection": {
                    "ice_state": "connected",
                    "peer_state": "connected",
                    "sdp": "private sdp",
                    "ice_candidate": "private address",
                },
                "milestones_ms": {"channel_open": 120, "first_audio": 800, "chat_title": "private"},
                "server_close": {"reason": "goodbye", "detail": "private detail"},
                "chat_id": "private-id",
            },
        }
        safe = sanitize_status(raw)
        self.assertEqual(safe["phase"], "active")
        self.assertEqual(safe["native"]["microphone_frames"], 42)
        self.assertEqual(safe["native"]["nonzero"], 39)
        self.assertEqual(safe["native"]["neteq"], {"late_packets": 3})
        self.assertEqual(safe["native"]["packet_sample_sizes"], [[960, 12], [441, 7]])
        self.assertEqual(safe["native"]["event_types"], {
            "thinking_update": 2, "chat_message_delta": 4,
        })
        self.assertEqual(safe["native"]["pcm_levels"], {
            "uplink_samples": 320, "uplink_rms": 125.5, "uplink_peak": 900,
        })
        self.assertEqual(safe["native"]["termination"], {
            "cause": "server_event", "terminal_event": "goodbye", "stop_origin": "none",
            "server_ended": True, "error_code": "voice_session_ended",
        })
        self.assertEqual(safe["native"]["pcm_metrics"]["live_vqe"]["vqe_output"], {
            "samples": 160, "frames": 1, "peak": 300, "clipped_samples": 0,
            "rms": 120.5, "dc_offset": -1.5, "silence_fraction": 0.1,
            "frame_rms_p10_proxy": 3.0,
        })
        self.assertEqual(safe["native"]["microphone_continuity"]["packet_sample_counts"], {"160": 4})
        self.assertEqual(safe["native"]["outbound_rtp"]["expected_timestamp_step"], 960)
        self.assertNotIn("path", safe["native"]["test_phrase_capture"])
        self.assertEqual(safe["last_call"]["connection"]["ice_state"], "connected")
        self.assertEqual(safe["last_call"]["milestones_ms"], {"channel_open": 120, "first_audio": 800})
        self.assertEqual(safe["last_call"]["server_close"], {"reason": "goodbye"})
        serialized = str(safe)
        for secret in ("secret-token", "private words", "private sdp", "private address", "private-id",
                       "secret-cookie", "private/audio.pcm", "private"):
            self.assertNotIn(secret, serialized)

    def test_session_id_lifecycle(self):
        session_id, event = session_transition("connecting", None)
        self.assertEqual(event, "session_start")
        self.assertIsNotNone(session_id)
        self.assertEqual(session_transition("active", session_id), (session_id, None))
        self.assertEqual(session_transition("idle", session_id), (session_id, "session_end"))
        ended_id, _ = session_transition("connecting", None)
        self.assertNotEqual(session_id, ended_id)

    def test_cpu_delta(self):
        result = cpu_delta(
            {"system_ticks": 1000, "idle_ticks": 700, "process_ticks": 40, "cpu_cores": 4},
            {"system_ticks": 1200, "idle_ticks": 820, "process_ticks": 50, "cpu_cores": 4},
        )
        self.assertEqual(result["system_busy_percent"], 40.0)
        self.assertEqual(result["native_cpu_percent_one_core"], 20.0)


if __name__ == "__main__":
    unittest.main()
