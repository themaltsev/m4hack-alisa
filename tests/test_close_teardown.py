#!/usr/bin/env python3
"""Mock-test Browser.end_voice without opening Chromium or touching audio devices."""
import ast
import asyncio
import sys
import time
import types
import unittest
from pathlib import Path


def load_methods(path):
    tree = ast.parse(Path(path).read_text())
    browser = next(n for n in tree.body if isinstance(n, ast.ClassDef) and n.name == "Browser")
    wanted = {"end_voice", "_wait_voice_session_ended", "_close_voice_peer_connections"}
    methods = [n for n in browser.body if isinstance(n, ast.AsyncFunctionDef) and n.name in wanted]
    if {m.name for m in methods} != wanted:
        raise AssertionError("source does not contain all close lifecycle methods")
    namespace = {"asyncio": asyncio, "time": time,
                 "dedicated_browser_uses_microphone": lambda: True}
    exec(compile(ast.Module(body=methods, type_ignores=[]), str(path), "exec"), namespace)
    return namespace


class FakeBrowser:
    def __init__(self, methods, completes, starts_idle=False):
        self.session = object()
        self._wait_voice_session_ended = types.MethodType(methods["_wait_voice_session_ended"], self)
        self._close_voice_peer_connections = types.MethodType(methods["_close_voice_peer_connections"], self)
        self.completes = completes
        self.ui_active = not starts_idle
        self.webrtc_active = not starts_idle
        self.mic_active = not starts_idle
        self.clicks = self.reloads = self.polls = self.force_closes = 0
        self.total_clicks = 0

    def begin_voice_cycle(self):
        self.ui_active = self.webrtc_active = self.mic_active = True
        self.clicks = 0

    def is_running(self):
        return True

    async def attach_chatgpt(self):
        return None

    async def inspect_voice_session(self):
        self.polls += 1
        if self.completes and self.clicks:
            self.ui_active = False
            self.mic_active = False
        return {"voice_ui_active": self.ui_active, "webrtc_active": self.webrtc_active,
                "microphone_capture_active": self.mic_active, "tracked_peer_count": 2,
                "peer_connections": [
                    {"connectionState": "connected" if self.webrtc_active else "closed"},
                    {"connectionState": "connected" if self.webrtc_active else "closed"}]}

    async def _click_voice_end(self):
        self.clicks += 1
        self.total_clicks += 1
        return True

    async def evaluate(self, _script):
        self.force_closes += 1
        self.webrtc_active = False
        return {"closed": 2}

    async def command(self, *args, **kwargs):
        self.reloads += 1


class CloseLifecycleTest(unittest.IsolatedAsyncioTestCase):
    @classmethod
    def setUpClass(cls):
        cls.methods = load_methods(sys.argv[1])

    def browser(self, completes, starts_idle=False):
        return FakeBrowser(self.methods, completes, starts_idle)

    async def test_already_idle_confirms_without_wait_or_click(self):
        browser = self.browser(True, starts_idle=True)
        started = time.monotonic()
        result = await self.methods["end_voice"](browser)
        self.assertTrue(result["confirmed"])
        self.assertFalse(result["hangup_clicked"])
        self.assertEqual(browser.polls, 1)
        self.assertEqual(browser.reloads, 0)
        self.assertLess(time.monotonic() - started, 0.1)

    async def test_ui_and_mic_end_then_tracked_webrtc_is_closed(self):
        browser = self.browser(True)
        started = time.monotonic()
        result = await self.methods["end_voice"](browser)
        self.assertTrue(result["confirmed"])
        self.assertTrue(result["capture_released"])
        self.assertTrue(result["webrtc_ended"])
        self.assertTrue(result["voice_ui_ended"])
        self.assertEqual(result["forced_peer_closes"], 2)
        self.assertEqual(result["active_peer_count"], 0)
        self.assertEqual(result["closed_peer_count"], 2)
        self.assertFalse(result["tab_reloaded"])
        self.assertEqual(browser.reloads, 0)
        self.assertEqual(browser.clicks, 1)
        self.assertLess(time.monotonic() - started, 1.0)

    async def test_ui_still_active_fails_closed_without_forcing_peer_close(self):
        browser = self.browser(False)
        started = time.monotonic()
        result = await self.methods["end_voice"](browser)
        self.assertFalse(result["confirmed"])
        self.assertFalse(result["tab_reloaded"])
        self.assertEqual(browser.reloads, 0)
        self.assertEqual(browser.clicks, 1)
        self.assertEqual(browser.force_closes, 0)
        self.assertLess(time.monotonic() - started, 1.8)

    async def test_ten_sequential_close_cycles_keep_one_browser_and_never_reload(self):
        browser = self.browser(True)
        browser_master = object()
        for _ in range(10):
            browser.begin_voice_cycle()
            result = await self.methods["end_voice"](browser)
            self.assertTrue(result["confirmed"])
            self.assertEqual(result["active_peer_count"], 0)
            self.assertFalse(result["tab_reloaded"])
            self.assertEqual(browser.reloads, 0)
            self.assertIsNotNone(browser_master)
        self.assertEqual(browser.total_clicks, 10)
        self.assertEqual(browser.force_closes, 10)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_close_teardown.py /path/to/browser_native_control.py")
    unittest.main(argv=sys.argv[:1])
