#!/usr/bin/env python3
"""Isolated model of packet_playback.c's fixed-20-ms playout/late test.

This deliberately models the observed source algorithm, not the installed .so.
It uses no sockets, audio devices, key material, or wall-clock sleeps.
"""
import unittest


def simulate(sender_period_us, frames=12000, startup_delay_us=40000,
             playout_period_us=20000, slots=32):
    expected = 0
    next_due = startup_delay_us
    pending = set()
    late = concealed = played = accepted = 0
    accepted_by_window = []
    window_accepted = 0

    for seq in range(frames):
        arrival = seq * sender_period_us
        while next_due <= arrival:
            if expected in pending:
                pending.remove(expected)
            else:
                concealed += 1
            played += 1
            expected += 1
            next_due += playout_period_us

        if seq < expected:
            late += 1
        elif seq - expected < slots:
            pending.add(seq)
            accepted += 1
            window_accepted += 1

        if (seq + 1) % 1000 == 0:
            accepted_by_window.append(window_accepted)
            window_accepted = 0

    return {"late": late, "concealed": concealed, "played": played,
            "accepted": accepted, "accepted_by_1000": accepted_by_window,
            "expected": expected, "last_seq": frames - 1}


class ReceiverDriftModelTest(unittest.TestCase):
    def test_nominal_sender_does_not_accumulate_sequence_lag(self):
        result = simulate(20000, frames=12000)
        self.assertEqual(result["late"], 0)
        self.assertGreater(result["accepted"], 11990)

    def test_slow_sender_eventually_has_all_new_packets_classified_late(self):
        # 20.1 ms/frame is only 0.5% slower than the receiver's fixed cadence.
        result = simulate(20100, frames=12000)
        self.assertGreater(result["late"], 11000)
        self.assertGreater(result["concealed"], 11000)
        self.assertEqual(result["accepted_by_1000"][-1], 0)
        self.assertGreater(result["accepted_by_1000"][0],
                           result["accepted_by_1000"][-2])


if __name__ == "__main__":
    unittest.main()
