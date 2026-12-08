#!/usr/bin/env python3
"""Mock-test selecting the active session X11 display without spawning Xvfb."""
import ast
import asyncio
import os
import subprocess
import sys
import types
import unittest
from pathlib import Path
from unittest.mock import patch


def load_start_display(path):
    tree = ast.parse(Path(path).read_text())
    browser = next(n for n in tree.body if isinstance(n, ast.ClassDef) and n.name == "Browser")
    method = next(n for n in browser.body if isinstance(n, ast.AsyncFunctionDef)
                  and n.name == "start_display")
    namespace = {"asyncio": asyncio, "os": os, "Path": Path, "subprocess": subprocess,
                 "shutil": __import__("shutil"), "secrets": __import__("secrets"),
                 "time": __import__("time")}
    exec(compile(ast.Module(body=[method], type_ignores=[]), str(path), "exec"), namespace)
    return namespace["start_display"]


class ChromiumDisplaySelectionTest(unittest.IsolatedAsyncioTestCase):
    @classmethod
    def setUpClass(cls):
        cls.method = load_start_display(sys.argv[1])

    async def test_inherits_active_session_display_and_does_not_fall_back_to_xvfb(self):
        fake = types.SimpleNamespace(display_proc=None, display_name=None, authority=None,
                                     background=True)
        self.method = types.MethodType(type(self).method, fake)
        env = {"DISPLAY": ":2", "XAUTHORITY": "/path/that/is/not-present"}
        with patch.dict(os.environ, env, clear=False):
            os.environ.pop("ALISA_BROWSER_DISPLAY", None)
            os.environ.pop("ALISA_BROWSER_XAUTHORITY", None)
            with patch("subprocess.run", return_value=types.SimpleNamespace(returncode=0)) as probe:
                await self.method()
        self.assertEqual(fake.display_name, ":2")
        self.assertIsNone(fake.authority)
        self.assertIsNone(fake.display_proc)
        self.assertFalse(fake.background)
        self.assertEqual(probe.call_count, 1)
        self.assertEqual(probe.call_args.kwargs["env"]["DISPLAY"], ":2")
        self.assertNotIn("XAUTHORITY", probe.call_args.kwargs["env"])


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_chromium_display_selection.py /path/to/browser_control.py")
    unittest.main(argv=sys.argv[:1])
