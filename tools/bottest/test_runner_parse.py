#!/usr/bin/env python3
"""#252 unit tests: steps-file regex quoting, camera reply matching, queue result polling.

  python -m unittest tools/bottest/test_runner_parse.py -v
"""
from __future__ import annotations

import re
import shlex
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "botperf"))

import runner  # noqa: E402
from runner import CHANNEL_CAST, match_cam_reply, parse_steps, regex_word  # noqa: E402

# journal lines (msg part) as the server logs them
HTT = "[HUNT_TOWN_TRAVEL] site=prepare bot='Asayza Crimsonvale' guid=65123 from=Thais to=Venore"
RESCUE = "[RESCUE_TP] done bot='Kyra Banefire' guid=65001 site=teleportToTemple how=waited ms=812"


def one(line: str):
    _, steps = parse_steps(line)
    assert len(steps) == 1, steps
    return steps[0]


class RegexQuotingTest(unittest.TestCase):
    def test_unquoted_pattern_keeps_inner_quotes(self):
        # the #240 shape: quotes inside an unquoted regex used to be stripped by shlex
        st = one(r"@srv expect src=srv msg~=\[HUNT_TOWN_TRAVEL\].*bot='Asayza Crimsonvale' min=1")
        self.assertEqual(st.kw["msg~"], r"\[HUNT_TOWN_TRAVEL\].*bot='Asayza Crimsonvale'")
        self.assertRegex(HTT, st.kw["msg~"])
        self.assertEqual(st.kw["min"], "1")
        self.assertEqual(st.kw["src"], "srv")

    def test_old_shlex_parse_was_broken(self):
        raw = r"msg~=\[HUNT_TOWN_TRAVEL\].*bot='Asayza Crimsonvale'"
        old = shlex.split(raw, posix=True)[0].split("=", 1)[1]
        self.assertEqual(old, "[HUNT_TOWN_TRAVEL].*bot=Asayza Crimsonvale")   # bracket class, quotes gone
        self.assertIsNone(re.search(old, HTT))

    def test_double_quoted_pattern_with_single_quotes(self):
        st = one('''@srv expect src=srv msg~="\\[RESCUE_TP\\] done bot='$BOT' .*how=waited" min=1 wait=10''')
        self.assertEqual(st.kw["msg~"], r"\[RESCUE_TP\] done bot='$BOT' .*how=waited")
        self.assertRegex(RESCUE, runner.subst(st.kw["msg~"], {"BOT": "Kyra Banefire"}))
        self.assertEqual(st.kw["wait"], "10")

    def test_single_quoted_pattern_with_double_quotes(self):
        st = one("""@srv expect src=srv msg~='say="hi there"' min=1""")
        self.assertEqual(st.kw["msg~"], 'say="hi there"')

    def test_wholly_quoted_matches_shell_semantics(self):
        for raw in ('"\\[X\\] a=\'b c\'"', "'a\\b \"c\"'", '"say \\"hi\\""', '"a\\\\b"', '""'):
            self.assertEqual(regex_word(raw), shlex.split(raw, posix=True)[0], raw)

    def test_unquoted_backslashes(self):
        st = one(r"@srv expect-none src=srv msg~=Lua\sScript\sError within=300")
        self.assertEqual(st.kw["msg~"], r"Lua\sScript\sError")
        # the old docstring spelling (doubled for shlex) still means the same regex
        st = one(r"@srv expect-none src=srv msg~=Lua\\sScript\\sError within=300")
        self.assertEqual(st.kw["msg~"], r"Lua\sScript\sError")
        self.assertRegex("[error] Lua Script Error: x", st.kw["msg~"])

    def test_cmd_expect_and_capture(self):
        st = one('''@srv cmd "$B" status expect="state=(IDLE|HUNTING) bot='$B'" capture=P:pos=(\\d+,\\d+,\\d+)''')
        self.assertEqual(st.pos, ["$B", "status"])
        self.assertEqual(st.kw["expect"], "state=(IDLE|HUNTING) bot='$B'")
        self.assertEqual(st.kw["capture"], r"P:pos=(\d+,\d+,\d+)")

    def test_non_regex_values_dequote_like_before(self):
        st = one('''@srv expect src=cli:p1 k=see_move bot='Aldo Fenwick' min=1 text="hello world"''')
        self.assertEqual(st.kw["bot"], "Aldo Fenwick")
        self.assertEqual(st.kw["text"], "hello world")

    def test_positionals_and_actor(self):
        st = one('''@cam:"Aldo Fenwick" say "hello there" again''')
        self.assertEqual(st.actor, "cam:Aldo Fenwick")
        self.assertEqual(st.pos, ["hello there", "again"])
        st = one('''@srv db "SELECT name FROM players WHERE name='Aldo Fenwick'" expect=Aldo''')
        self.assertEqual(st.pos, ["SELECT name FROM players WHERE name='Aldo Fenwick'"])
        st = one('''@srv note "a=b"''')
        self.assertEqual(st.pos, ["a=b"])   # a quoted key=value is positional
        self.assertEqual(st.kw, {})

    def test_semicolons_and_comments(self):
        _, steps = parse_steps('''@srv audit watch "$B1" ; audit on expect="enabled=on"  # trailing ; comment\n'''
                               '''@srv expect src=srv msg~="party=#[0-9]+ x" min=1 # c\n''')
        self.assertEqual([s.verb for s in steps], ["audit", "audit", "expect"])
        self.assertEqual(steps[0].pos, ["watch", "$B1"])
        self.assertEqual(steps[1].kw["expect"], "enabled=on")
        self.assertEqual(steps[2].kw["msg~"], "party=#[0-9]+ x")   # '#' inside quotes is not a comment
        st = one("@srv expect src=srv msg~=party=#[0-9]+ min=1")
        self.assertEqual(st.kw["msg~"], "party=#[0-9]+")           # nor in the middle of a token

    def test_unclosed_quote_is_infra(self):
        with self.assertRaises(runner.Infra):
            parse_steps('@srv expect msg~="abc min=1')

    def test_header_untouched(self):
        hdr, steps = parse_steps("# SCENARIO: x   SEED: 0   WAKEPROX: off\n@p1 login\n")
        self.assertEqual(hdr, {"SCENARIO": "x", "SEED": "0", "WAKEPROX": "off"})
        self.assertEqual(steps[0].verb, "login")


def ev(seq, k, text, **f):
    return {"seq": seq, "k": k, "text": text, "ts": 1000.0 + seq, **f}


def talk(seq, text, name=""):
    return ev(seq, "see_talk", text, channel=CHANNEL_CAST, name=name, mode=8)


def msg(seq, text):
    return ev(seq, "see_msg", text, mode=28, mode_name="Status")


CMD = '/cavebot "Aldo Fenwick" teleport 32369,32215,7'
ECHO = "> " + CMD


class CamReplyTest(unittest.TestCase):
    def test_depot_message_before_the_echo_is_not_the_reply(self):
        # #252 B2: the bot stepped on a depot just before the reply arrived
        evs = [msg(11, "Your depot contains 0 items. Your stash contains 0 items."),
               talk(12, ECHO), msg(13, "[cavebot] teleported to 32369,32215,7"), talk(14, "lagmark @ 123")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual([e["text"] for e in r["lines"]], ["[cavebot] teleported to 32369,32215,7"])
        self.assertEqual(r["anchor"], "echo+fence")

    def test_unsolicited_inside_the_window_is_dropped(self):
        evs = [talk(12, ECHO), msg(13, "Your depot contains 3 items. Your stash contains 0 items."),
               msg(14, "[cavebot] teleported"), talk(15, "lagmark @ 1")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual([e["text"] for e in r["lines"]], ["[cavebot] teleported"])
        self.assertEqual(len(r["dropped"]), 1)

    def test_messages_after_the_fence_belong_to_nobody(self):
        evs = [talk(12, ECHO), msg(13, "line 1"), msg(14, "line 2"), talk(15, "lagmark @ 1"),
               msg(16, "Loot of a rat: nothing"), msg(17, "line 3 of a later command")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual([e["text"] for e in r["lines"]], ["line 1", "line 2"])

    def test_previous_command_reply_is_excluded(self):
        prev = '/cavebot "Aldo Fenwick" status'
        evs = [talk(5, "> " + prev), msg(6, "state=IDLE"), talk(7, "lagmark @ 1"),
               msg(8, "state=IDLE (late duplicate)"), talk(12, ECHO), msg(13, "ok"), talk(14, "lagmark @ 2")]
        r = match_cam_reply(evs, ECHO, 4)
        self.assertEqual([e["text"] for e in r["lines"]], ["ok"])

    def test_fence_before_the_echo_is_ignored(self):
        evs = [talk(11, "lagmark @ 0"), talk(12, ECHO), msg(13, "ok"), talk(14, "lagmark @ 2")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual(r["fence"]["seq"], 14)
        self.assertEqual([e["text"] for e in r["lines"]], ["ok"])

    def test_cast_operator_notice_is_part_of_the_reply(self):
        evs = [talk(12, ECHO), talk(13, "Cast operator: /cavebot did not handle that command."),
               talk(14, "hi all", name="Some Viewer"), talk(15, "lagmark @ 2")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual([e["text"] for e in r["lines"]], ["Cast operator: /cavebot did not handle that command."])

    def test_no_fence_is_open_ended(self):
        evs = [talk(12, ECHO), msg(13, "hibernating"), msg(14, "done")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual(r["anchor"], "echo")
        self.assertEqual(len(r["lines"]), 2)

    def test_no_echo_falls_back_to_since_seq(self):
        evs = [msg(9, "old"), msg(13, "Your depot contains 0 items."), msg(14, "reply")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual(r["anchor"], "none")
        self.assertEqual([e["text"] for e in r["lines"]], ["reply"])

    def test_combat_log_of_a_hunting_bot_is_dropped(self):
        # measured in the #252 live run on a hunting knight: these reach the camera as see_msg
        noise = ["You lose 5 hitpoints.", "You lose 98 hitpoints due to an attack by a wereboar.",
                 "A wereboar loses 193 hitpoints due to your  attack.", "A wereboar healed itself for 83 hitpoints.",
                 "You are poisoned.", "You are paralyzed.", "You gained 3000 experience points.",
                 "You were restored for 152 mana", "Momentum was triggered.", "You dodged an attack.",
                 "Loot of a wereboar: 12 gold coins", "Your depot contains 0 items. Your stash contains 0 items."]
        evs = [talk(12, ECHO)] + [msg(13 + i, t) for i, t in enumerate(noise)]
        evs += [msg(40, "[cavebot] Bot 'Aldo Fenwick': state=HUNTING pos=(1,2,8)"), talk(41, "lagmark @ 1")]
        r = match_cam_reply(evs, ECHO, 10)
        self.assertEqual([e["text"] for e in r["lines"]], ["[cavebot] Bot 'Aldo Fenwick': state=HUNTING pos=(1,2,8)"])
        self.assertEqual(len(r["dropped"]), len(noise))

    def test_cavebot_replies_are_never_unsolicited(self):
        for t in ("[cavebot] Bot 'X': state=IDLE", "Bot 'X' is hibernated. Use wake", "Unknown command",
                  "[BOT_CFG] BOT_NAV_REALISM keys", "  botLaneEnable = true", "wakeproximity=on",
                  "Cast operator: /cavebot did not handle that command."):
            self.assertIsNone(runner.UNSOLICITED_RE.match(t), t)

    def test_echo_must_match_exactly(self):
        evs = [talk(12, "> /cavebot \"Aldo Fenwick\" status"), msg(13, "x"), talk(14, "lagmark @ 1")]
        self.assertIsNone(match_cam_reply(evs, ECHO, 10)["echo"])


class FakeHub:
    """Just enough of hub.Hub for Runner.cam_command: the server answers a /lagmark only if the
    previous answered one was handled >= 200 ms earlier (protocolgame.cpp debounce)."""

    def __init__(self, debounce_first=False):
        import itertools
        self.seq = itertools.count(1)
        self.client = type("C", (), {"events": [], "closed": False})()
        self.clients = {"c1": self.client}
        self.debounce_first = debounce_first
        self.fences = 0
        self.records = []

    def log(self, k, **f):
        self.records.append((k, f))

    def _add(self, k, text, **f):
        self.client.events.append({"seq": next(self.seq), "k": k, "text": text, "ts": 0.0, **f})

    async def cmd(self, name, verb, timeout=30, **args):
        text = args["text"]
        if text.startswith("/cavebot"):
            self._add("see_talk", "> " + text, channel=CHANNEL_CAST, name="")
            self._add("see_msg", "You lose 5 hitpoints.")           # another task, same window
            self._add("see_msg", "[cavebot] Bot 'Aldo Fenwick': state=IDLE")
        elif text == "/lagmark":
            self.fences += 1
            if not (self.debounce_first and self.fences == 1):
                self._add("see_talk", f"lagmark @ {self.fences}", channel=CHANNEL_CAST, name="")
        return {"ok": True, "ts": 1.0}

    async def wait_event(self, name, pred, timeout, since_seq=0):
        return next((e for e in self.client.events if e["seq"] > since_seq and pred(e)), None)


class CamCommandTest(unittest.TestCase):
    def run_cmd(self, hub):
        import asyncio
        r = runner.Runner.__new__(runner.Runner)
        r.hub, r.last_fence, r.last_cmd_meta, r.last_cmd_ms = hub, {}, {}, None
        out = asyncio.run(r.cam_command("c1", "Aldo Fenwick", "status", 10))
        return r, out

    def test_reply_between_echo_and_fence(self):
        r, out = self.run_cmd(FakeHub())
        self.assertEqual(out, "[cavebot] Bot 'Aldo Fenwick': state=IDLE")
        self.assertEqual(r.last_cmd_meta["anchor"], "echo+fence")
        self.assertEqual(r.last_cmd_meta["dropped"], ["You lose 5 hitpoints."])

    def test_swallowed_fence_is_resent(self):
        old = runner.FENCE_RETRY_S
        runner.FENCE_RETRY_S = 0.1
        try:
            hub = FakeHub(debounce_first=True)
            r, out = self.run_cmd(hub)
        finally:
            runner.FENCE_RETRY_S = old
        self.assertEqual(hub.fences, 2)
        self.assertEqual(out, "[cavebot] Bot 'Aldo Fenwick': state=IDLE")
        self.assertEqual(r.last_cmd_meta["anchor"], "echo+fence+retry")
        self.assertEqual(sum(1 for k, _ in hub.records if k == "lagmark_fence"), 2)


class QueueResultTest(unittest.TestCase):
    def test_reply_ready(self):
        from driver import reply_ready
        self.assertFalse(reply_ready(None))
        self.assertFalse(reply_ready(["0", "0", "0"]))
        self.assertFalse(reply_ready(["1", "0", "0"]))   # claimed (#233), result not written yet
        self.assertTrue(reply_ready(["1", "1", "1"]))
        self.assertTrue(reply_ready(["1", "1", "0"]))
        self.assertTrue(reply_ready(["1", "0", "1"]))

    def test_send_waits_past_the_claim(self):
        from driver import BotCommandDriver, DbConfig

        class Fake(BotCommandDriver):
            def __init__(self):
                super().__init__(DbConfig(host="h", user="u", password="p"), poll_interval=0, timeout=5)
                self.polls = [["0", "0", "0"], ["1", "0", "0"], ["1", "0", "0"], ["1", "1", "1"]]
                self.reads = 0

            def _sql(self, statement, _retry=True):
                if statement.startswith("INSERT"):
                    return [["4242"]]
                return [self.polls.pop(0)]

            def _read_result(self, cmd_id):
                self.reads += 1
                return "state=IDLE"

        d = Fake()
        self.assertEqual(d.send("Aldo Fenwick", "status"), "state=IDLE")
        self.assertEqual(d.last_id, 4242)
        self.assertEqual(d.polls, [])     # it kept polling through both claim-only rows
        self.assertEqual(d.reads, 1)

    def test_timeout_says_claimed(self):
        from driver import BotCommandDriver, CommandError, DbConfig

        class Fake(BotCommandDriver):
            def _sql(self, statement, _retry=True):
                return [["7"]] if statement.startswith("INSERT") else [["1", "0", "0"]]

        d = Fake(DbConfig(host="h", user="u", password="p"), poll_interval=0.01, timeout=0.1)
        with self.assertRaises(CommandError) as cm:
            d.send("_global", "status")
        self.assertIn("claimed", str(cm.exception))
        self.assertIn("id=7", str(cm.exception))


class ProvisionSpecTest(unittest.TestCase):
    """#431: `@srv provision kit=<name>` -> the engine's `harness provision` argument."""
    CFG = {"players": {"p1": "Harness One", "p2": "Some Player"}}

    def test_trade_kit(self):
        spec = runner.provision_spec(self.CFG, "trade")
        self.assertTrue(spec.startswith("Harness One;clear=1;bank=100000;items="), spec)
        items = dict(tuple(map(int, t.split("x"))) for t in spec.split("items=")[1].split(","))
        self.assertEqual(items[3043], 10)   # crystal coins: the scenarios pay with slot=3043
        self.assertEqual(items[3031], 100)  # gold coins: the underpaid offers (slot=3031)
        for needed in (239, 3003, 3372):   # sold to bots / wts in rounds 13-14
            self.assertIn(needed, items)

    def test_empty_kit(self):
        self.assertEqual(runner.provision_spec(self.CFG, "empty"), "Harness One;clear=1;bank=0;items=")

    def test_every_kit_fits_the_engine_limits(self):
        import json
        kits = json.loads(runner.KITS_PATH.read_text(encoding="utf-8"))["kits"]
        for name, kit in kits.items():
            pieces = sum(-(-c // 100) if i in (3043, 3035, 3031, 239) else c for i, c in kit["items"])
            self.assertLessEqual(pieces, 20, name)   # one backpack, no sub-containers
            runner.provision_spec(self.CFG, name)

    def test_refusals(self):
        with self.assertRaises(ValueError):
            runner.provision_spec(self.CFG, "nope")
        with self.assertRaises(ValueError):
            runner.provision_spec(self.CFG, "trade", "p9")
        with self.assertRaises(ValueError):
            runner.provision_spec(self.CFG, "trade", "p2")   # not a "Harness ..." character

    def test_steps_parse(self):
        st = one("@srv provision kit=trade via=queue")
        self.assertEqual((st.actor, st.verb, st.kw), ("srv", "provision", {"kit": "trade", "via": "queue"}))


if __name__ == "__main__":
    unittest.main()
