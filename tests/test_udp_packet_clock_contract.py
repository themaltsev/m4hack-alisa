#!/usr/bin/env python3
"""Read-only sender packet contract check; it never opens a socket."""
import importlib.util
import sys
import unittest
from pathlib import Path


def load_encoder(path):
    path = Path(path)
    spec = importlib.util.spec_from_file_location("alice_packet_audio", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


class PacketClockContractTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.module = load_encoder(sys.argv[1])

    def test_fixed_frame_sequence_header_has_no_sender_timestamp(self):
        encoder = self.module.PacketEncoder(bytes(range(40)))
        try:
            p0 = encoder.packet(bytes(self.module.FRAME_BYTES), 0)
            p1 = encoder.packet(bytes(self.module.FRAME_BYTES), 1)
        finally:
            encoder.close()
        self.assertEqual(p0[:4], b"AVP1")
        self.assertEqual(p0[4:12], bytes(range(32, 40)))
        self.assertEqual(int.from_bytes(p0[12:16], "big"), 0)
        self.assertEqual(int.from_bytes(p1[12:16], "big"), 1)
        self.assertEqual(self.module.FRAME_BYTES, 3840)
        self.assertEqual(len(p0[:16]), 16)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_udp_packet_clock_contract.py /path/to/packet_audio.py")
    unittest.main(argv=sys.argv[:1])
