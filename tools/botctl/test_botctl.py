#!/usr/bin/env python3
"""#448 self-test: botctl's FAULT classification (exit 2) of a server reply.

  python -m unittest tools/botctl/test_botctl.py -v

Counters such as `failed=0` / `errors=3` are telemetry inside a status reply and must stay OK; a reply
that says the command did not run ("not found", "Usage:", "... failed", "ERROR ...") stays FAULT.
Nothing here opens a DB connection.
"""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import botctl  # noqa: E402


class FaultClassification(unittest.TestCase):
    OK = [
        # the #448 report: every `guilds players` reply carries failed=N
        "[GUILD_PLAYER] switch=on status=idle (members=1 guilds=1 invites=0 queued=0) phase=0 talk=loaded lines=40 "
        "replies=6 members=1 guilds=1 invites=0 queued=0 pending=0 total: polls=12 invites=2 accepted=1 declined=1 "
        "waited=0 left=0 removed=0 failed=0 lines=3 heard=1",
        "[GUILD_PLAYER] ... failed=3 lines=0",        # a non-zero counter is still only a counter
        "[GUILD] reconcile ok errors=0 writes=4",
        "summary error=0 failed: 0",
        "FAILED=0 ERROR=0",                            # case-insensitive, like the fault words
        "Bot 'Kaelis Duke' pinned=yes (total pinned=1) hibSkips=0 hibSkipsTotal=0",
        "",
    ]
    FAULT = [
        "Bot 'Nobody' not found",
        "Unknown command: frobnicate",
        "Usage: /cavebot <bot> <cmd>",
        "Hunt script 9999 not found",
        "Player Foo is not online",
        "ERROR: no bot-DB worker",
        "[GUILD_PLAYER] FAILED read: timeout (0 op(s) in the job); next read in 30 s",
        "wake failed: in-view guard holds the landing",
        "failed=0 then the write failed",              # a counter does not mask a real failure later on the line
        "status errors=0 ERROR in job",
    ]

    def test_counters_are_ok(self):
        for reply in self.OK:
            with self.subTest(reply=reply):
                self.assertFalse(botctl.is_fault(reply))

    def test_failures_are_fault(self):
        for reply in self.FAULT:
            with self.subTest(reply=reply):
                self.assertTrue(botctl.is_fault(reply))

    def test_only_first_line_counts(self):
        self.assertFalse(botctl.is_fault("[GUILD_PLAYER] switch=on failed=0\n  op 3 failed: rolled back"))
        self.assertTrue(botctl.is_fault("Usage: guilds players on|off\nfailed=0"))


if __name__ == "__main__":
    unittest.main()
