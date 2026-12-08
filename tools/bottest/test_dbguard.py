#!/usr/bin/env python3
"""#266 self-test: no repo tool that writes bot_commands / bot tables can target the live DB.

  python -m unittest tools/bottest/test_dbguard.py -v

`.claude/secrets.local` names the LIVE 15.00 `canary` in DB_NAME (other tools read it from there),
so these tests feed the harness a synthetic secrets file with exactly that value and prove every
path refuses it: the runner with the default config, explicit --profile flags, the HARNESS_PROFILE
env override, a profile that names `canary` itself, and the other writers (bot_commands driver,
botctl, live_check, import_to_mysql, bot_script_importer, the monk-conversion script, the
population SQL). Nothing here opens a DB connection: every refusal happens before one.
"""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent
REPO = TOOLS.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(TOOLS / "botperf"))

import dbguard  # noqa: E402
import hub as H  # noqa: E402
import runner  # noqa: E402

LIVE = "canary"
REFUSED = dbguard.ProductionDbRefused


class Secrets:
    """Point the harness at a synthetic .claude/secrets.local (DB_NAME = the live DB, like the real one)."""

    def __init__(self, db_name=LIVE):
        self.dir = tempfile.mkdtemp(prefix="dbguard_")
        self.path = Path(self.dir) / "secrets.local"
        self.path.write_text("export DB_HOST=10.255.255.1\nexport DB_USER=nobody\nexport DB_PASS=x\n"
                             f'export DB_NAME="{db_name}"\n', encoding="utf-8")
        real = H.secret_path
        self.patch = mock.patch.object(H, "secret_path",
                                       lambda rel: self.path if rel == ".claude/secrets.local" else real(rel))

    def __enter__(self):
        self.patch.start()
        return self

    def __exit__(self, *exc):
        self.patch.stop()
        shutil.rmtree(self.dir, ignore_errors=True)


def harness_json(**top) -> Path:
    """A copy of the committed harness.json with top-level keys replaced (None = removed)."""
    cfg = json.loads((HERE / "harness.json").read_text(encoding="utf-8"))
    for k, v in top.items():
        if v is None:
            cfg.pop(k, None)
        else:
            cfg[k] = v
    d = Path(tempfile.mkdtemp(prefix="dbguard_cfg_"))
    p = d / "harness.json"
    p.write_text(json.dumps(cfg), encoding="utf-8")
    return p


class NoEnv:
    """No HARNESS_PROFILE / BOTPERF_* in the environment unless a test sets them."""

    def __enter__(self):
        self.saved = {k: os.environ.pop(k) for k in list(os.environ)
                      if k in ("HARNESS_PROFILE", "BOTPERF_DB", "BOTPERF_DB_HOST", "BOT_IMPORTER_DB")}
        return self

    def __exit__(self, *exc):
        for k in ("HARNESS_PROFILE", "BOTPERF_DB", "BOTPERF_DB_HOST", "BOT_IMPORTER_DB"):
            os.environ.pop(k, None)
        os.environ.update(self.saved)


class GuardCoreTest(unittest.TestCase):
    def test_live_db_refused_in_every_spelling(self):
        for name in ("canary", "CANARY", " canary ", "`canary`", "'canary'", "Canary"):
            with self.assertRaises(REFUSED, msg=name):
                dbguard.require_test_db(name, "t")
        for name in ("", None, "canary_prod", "mysql", "canary_1525"):
            with self.assertRaises(REFUSED, msg=repr(name)):
                dbguard.require_test_db(name, "t")

    def test_allowlist_passes(self):
        for name in dbguard.TEST_DBS:
            self.assertEqual(dbguard.require_test_db(name.upper(), "t"), name)
        self.assertNotIn(LIVE, dbguard.TEST_DBS)

    def test_message_is_clear(self):
        with self.assertRaises(REFUSED) as cm:
            dbguard.require_test_db("canary", "the tool")
        msg = str(cm.exception)
        self.assertIn("REFUSED (#266)", msg)
        self.assertIn("LIVE 15.00", msg)
        self.assertIn("canary_1525_port", msg)

    def test_cli(self):
        ok = subprocess.run([sys.executable, str(TOOLS / "dbguard.py"), "check", "canary_1525_port"])
        bad = subprocess.run([sys.executable, str(TOOLS / "dbguard.py"), "check", "canary"],
                             capture_output=True, text=True)
        self.assertEqual(ok.returncode, 0)
        self.assertEqual(bad.returncode, 3)
        self.assertIn("REFUSED", bad.stderr)


class HarnessConfigTest(unittest.TestCase):
    """Every harness.json profile either resolves to a test DB or is refused -- none reaches `canary`."""

    def test_default_profile_is_the_lxc_test_db(self):
        with NoEnv(), Secrets():
            cfg = H.load_config()
            self.assertEqual(cfg["profile"], "lxc-port-dropin")
            self.assertTrue(H.db_target().startswith("canary_1525_port@"))

    def test_old_default_base_config_refused(self):
        # before #266 no profile meant the base keys -> secrets.local DB_NAME = canary
        with NoEnv(), Secrets():
            H.load_config(path=harness_json(default_profile=None))
            with self.assertRaises(REFUSED):
                H.load_db_secrets()

    def test_explicit_profile_without_db_name_refused(self):
        with NoEnv(), Secrets():
            H.load_config(profile="lxc-1500")
            with self.assertRaises(REFUSED):
                H.db_target()

    def test_env_profile_override_refused(self):
        with NoEnv(), Secrets():
            os.environ["HARNESS_PROFILE"] = "lxc-1500"
            H.load_config()
            with self.assertRaises(REFUSED):
                H.db_target()

    def test_profile_naming_canary_refused(self):
        cfg = json.loads((HERE / "harness.json").read_text(encoding="utf-8"))
        cfg["profiles"]["evil"] = {"db_name": "canary"}
        with NoEnv(), Secrets(db_name="canary_1525_port"):
            H.load_config(path=harness_json(profiles=cfg["profiles"]), profile="evil")
            with self.assertRaises(REFUSED):
                H.db_query("SELECT 1")   # refused before mysql.exe is ever started

    def test_secrets_naming_a_test_db_still_needs_the_allowlist(self):
        with NoEnv(), Secrets(db_name="canary"):
            H.load_config(path=harness_json(default_profile=None))
            with self.assertRaises(REFUSED):
                H.load_db_secrets()
        with NoEnv(), Secrets(db_name="canary_1525_port"):
            H.load_config(path=harness_json(default_profile=None))
            self.assertEqual(H.load_db_secrets()["DB_NAME"], "canary_1525_port")

    def test_every_committed_profile(self):
        profiles = json.loads((HERE / "harness.json").read_text(encoding="utf-8"))["profiles"]
        with NoEnv(), Secrets():
            for name, prof in profiles.items():
                H.load_config(profile=name)
                if prof.get("db_name"):
                    self.assertIsNone(dbguard.why_refused(prof["db_name"]), name)
                    self.assertTrue(H.db_target().startswith(prof["db_name"] + "@"), name)
                else:
                    with self.assertRaises(REFUSED, msg=name):
                        H.db_target()


class RunnerRefusesTest(unittest.TestCase):
    """The real Runner and runner.py CLI stop before creating a run dir or starting anything."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="dbguard_run_"))
        self.steps = self.tmp / "t.steps"
        self.steps.write_text("# SCENARIO: dbguard_selftest\n@srv cmd _global status\n", encoding="utf-8")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def args(self, **kw):
        a = dict(run_id="dbguard_selftest_never_created", profile=None, label=None, no_botcfg=True,
                 watch_max_min=None, visible=False, show=False, hidden=True, client_dir=None, var=[])
        a.update(kw)
        return type("A", (), a)()

    def assert_refused(self, **kw):
        with self.assertRaises(runner.Infra) as cm:
            runner.Runner(self.steps, self.args(**kw))
        self.assertIn("REFUSED (#266)", str(cm.exception))
        self.assertFalse((REPO / "runs" / "dbguard_selftest_never_created").exists())

    def test_explicit_flag(self):
        with NoEnv(), Secrets():
            self.assert_refused(profile="lxc-1500")

    def test_env_override(self):
        with NoEnv(), Secrets():
            os.environ["HARNESS_PROFILE"] = "lxc-1500"
            self.assert_refused()

    def test_old_default(self):
        with NoEnv(), Secrets(), mock.patch.object(H, "HERE", harness_json(default_profile=None).parent):
            self.assert_refused()

    def test_cli_check_db(self):
        """runner.py --check-db with the REAL .claude/secrets.local (DB_NAME = canary)."""
        if not H.secret_path(".claude/secrets.local").exists():
            self.skipTest("no .claude/secrets.local on this machine")
        env = {k: v for k, v in os.environ.items() if k != "HARNESS_PROFILE"}
        ok = subprocess.run([sys.executable, str(HERE / "runner.py"), "--check-db"],
                            capture_output=True, text=True, env=env)
        bad = subprocess.run([sys.executable, str(HERE / "runner.py"), "--check-db", "--profile", "lxc-1500"],
                             capture_output=True, text=True, env=env)
        envbad = subprocess.run([sys.executable, str(HERE / "runner.py"), "--check-db"],
                                capture_output=True, text=True, env=dict(env, HARNESS_PROFILE="lxc-1500"))
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
        self.assertIn("PROFILE lxc-port-dropin db=canary_1525_port@", ok.stdout)
        for r in (bad, envbad):
            self.assertEqual(r.returncode, runner.EXIT_INFRA, r.stdout + r.stderr)
            self.assertIn("REFUSED (#266)", r.stdout)


class OtherWritersTest(unittest.TestCase):
    def test_driver_refuses(self):
        from driver import BotCommandDriver, DbConfig
        with self.assertRaises(REFUSED):
            BotCommandDriver(DbConfig(host="10.255.255.1", user="u", password="p", database="canary"))
        self.assertEqual(DbConfig(host="h", user="u", password="p").database, "canary_1525_port")
        BotCommandDriver(DbConfig(host="h", user="u", password="p", database="canary_1525_port"))

    def test_driver_env_override_refused(self):
        from driver import BotCommandDriver, DbConfig
        with NoEnv(), Secrets() as s:
            os.environ["BOTPERF_DB"] = "canary"
            with self.assertRaises(REFUSED):
                BotCommandDriver(DbConfig.from_secrets(str(s.path)))
            os.environ.pop("BOTPERF_DB")
            # no override: the LXC test DB, NOT secrets.local DB_NAME
            self.assertEqual(DbConfig.from_secrets(str(s.path)).database, "canary_1525_port")

    def test_botctl_refuses(self):
        r = subprocess.run([sys.executable, str(TOOLS / "botctl" / "botctl.py"), "--db", "canary", "status"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 4, r.stdout + r.stderr)
        self.assertIn("REFUSED (#266)", r.stdout)

    def test_live_check_refuses(self):
        r = subprocess.run([sys.executable, str(TOOLS / "bot_route_gen" / "live_check.py"), "--gen", ".",
                            "--db", "canary", "--secrets", "nonexistent"], capture_output=True, text=True)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("REFUSED (#266)", r.stderr + r.stdout)

    def test_import_to_mysql_refuses(self):
        try:
            import mysql.connector  # noqa: F401
        except ImportError:
            self.skipTest("mysql.connector not installed")
        r = subprocess.run([sys.executable, str(TOOLS / "bot_csv" / "import_to_mysql.py"), "--db", "canary",
                            "--host", "10.255.255.1"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn("REFUSING (#266)", r.stdout)
        r = subprocess.run([sys.executable, str(TOOLS / "bot_csv" / "import_to_mysql.py"), "--db", "canary",
                            "--i-mean-it"], capture_output=True, text=True)
        self.assertNotEqual(r.returncode, 0)   # the old override flag is gone

    def test_script_importer_refuses(self):
        try:
            import mysql.connector  # noqa: F401
        except ImportError:
            self.skipTest("mysql.connector not installed")
        sys.path.insert(0, str(TOOLS / "bot_script_importer"))
        import db as importer_db
        with NoEnv():
            with self.assertRaises(REFUSED):
                importer_db.get_connection()          # config.py names canary
            os.environ["BOT_IMPORTER_DB"] = "canary"
            with self.assertRaises(REFUSED):
                importer_db.get_connection()
            os.environ["BOT_IMPORTER_DB"] = "canary_scratch"
            self.assertEqual(importer_db.guarded_config()["database"], "canary_scratch")

    def test_monk_script_refuses(self):
        bash = shutil.which("bash")
        if not bash:
            self.skipTest("no bash")
        out = tempfile.mkdtemp(prefix="dbguard_monk_")
        try:
            for name in ("apply_monk_conversion.sh", "apply_level_redistribution.sh"):  # #476
                script = (TOOLS / "bot_population_generator" / name).as_posix()
                for mode in ("apply", "rollback"):
                    r = subprocess.run([bash, script, mode, "x.sql"], capture_output=True, text=True,
                                       env=dict(os.environ, DB_NAME="canary", DB_HOST="10.255.255.1", OUT_DIR=out,
                                                PATH=os.environ.get("PATH", "")))
                    self.assertEqual(r.returncode, 9, name + mode + r.stdout + r.stderr)
                    self.assertIn("REFUSED (#266)", r.stderr)
        finally:
            shutil.rmtree(out, ignore_errors=True)

    def test_monk_script_allowlist_in_sync(self):
        for name in ("apply_monk_conversion.sh", "apply_level_redistribution.sh"):  # #476
            text = (TOOLS / "bot_population_generator" / name).read_text(encoding="utf-8")
            line = next(l for l in text.splitlines() if l.startswith("TEST_DBS="))
            self.assertEqual(set(line.split("=", 1)[1].strip('"').split()), set(dbguard.TEST_DBS), name)

    def test_harness_provision_allowlist_in_sync(self):
        # #431: the engine's `harness provision` refuses every DB off this list (bot_command.cpp)
        text = (TOOLS.parent / "src" / "creatures" / "players" / "bot" / "bot_command.cpp").read_text(encoding="utf-8")
        m = re.search(r"kHarnessTestDbs\s*\{(.*?)\};", text, re.S)
        self.assertIsNotNone(m)
        self.assertEqual(set(re.findall(r'"([^"]+)"', m.group(1))), set(dbguard.TEST_DBS))

    def test_population_sql_guard(self):
        sys.path.insert(0, str(TOOLS / "bot_population_generator"))
        import generate
        sql = "\n".join(generate.sql_test_db_guard())
        for d in dbguard.TEST_DBS:
            self.assertIn(f"'{d}'", sql)
        self.assertNotIn("'canary'", sql)
        head = (TOOLS / "bot_population_generator" / "bot_population_setup.sql").read_text(encoding="utf-8")[:3000]
        self.assertIn(sql, head)   # the committed seed carries the same guard before its first write
        self.assertLess(head.index("EXECUTE bot_db_guard_stmt"), head.index("INSERT INTO"))


if __name__ == "__main__":
    unittest.main()
