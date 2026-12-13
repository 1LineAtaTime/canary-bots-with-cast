"""Synthetic feed checks. No Docker, network, GitHub credentials or real game data."""

import importlib.util
import io
import json
import os
import subprocess
import tempfile
import unittest
from contextlib import redirect_stderr
from datetime import UTC, datetime
from pathlib import Path
from unittest.mock import MagicMock, Mock, patch

SPEC = importlib.util.spec_from_file_location(
    "eve_export", Path(__file__).with_name("eve-export.py")
)
eve = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(eve)

NOW = 1_800_000_000
SHA = "a" * 40
PRIVATE = "PRIVATE /user/name secret=123\n\x1b[31m"
SUCCESS = {"status": "completed", "conclusion": "success"}


def iso(now):
    return datetime.fromtimestamp(now, UTC).isoformat()


def digest(now):
    return {
        "compose_project": "canary-bots-wsl",
        "generated_at": iso(now),
        "verdict": "RED",
        "window_seconds": 2700,
        "history": {"path": PRIVATE},
        "lens_enabled": False,
        "status": {"players_online": 5, "server_name": PRIVATE},
        "services": [
            {
                "service": "game",
                "state": "running",
                "health": "unhealthy",
                "restarts": 1,
                "container": PRIVATE,
                "uptime_seconds": 5,
            },
            {"service": PRIVATE, "state": "exited", "health": "none"},
        ],
        "grizzle_live": {
            "xp": 4000,
            "level": 8,
            "last_observation": now - 2,
            "script": PRIVATE,
        },
        "grizzle_age_seconds": 2,
        "grizzle_persisted": {
            "id": 65001,
            "experience": 3999,
            "level": 8,
            "name": PRIVATE,
        },
        "logs": {
            "game": {
                "top_signatures": [{"signature": PRIVATE}],
                "error_lines": 3,
                "log_clock": {"skew_seconds": -456, "newest_entry": PRIVATE},
                "save_health": {"last_save_count": 0},
                "census": {
                    "version": 2,
                    "age_seconds": 3,
                    "state": "available",
                    "sampled_at": iso(now - 3),
                    "counts": {
                        "version": 2,
                        "available": True,
                        "active": 10,
                        "awake": 4,
                        "hibernated": 6,
                        "materialized": 4,
                        "humans": 1,
                        "anchors": 1,
                        "viewers": 0,
                        "registered": 10,
                        "watched_bots": 0,
                        "reason": PRIVATE,
                    },
                },
            },
            "brain": None,
        },
        "endpoints": {
            "web": {"reachable": False, "url": PRIVATE},
            PRIVATE: {"reachable": True},
        },
        "warnings": ["brain log scan failed: " + PRIVATE, PRIVATE],
        "findings": [
            "the party cap refused 2 group admissions since game start",
            PRIVATE,
        ],
        "next_actions": [PRIVATE],
    }


def track(now):
    return {
        "data": {
            "bot": "brain:65001",
            "sampled_at": now,
            "points": [PRIVATE],
            "episodes": {
                "total": 2,
                "truncated": True,
                "recent": [
                    {
                        "bot": 65001,
                        "started": now - 1.7,
                        "action": "hunt",
                        "status": "failed",
                        "reason": "route_unavailable",
                        "xp_delta": 0.0,
                        "defeats_delta": 0.0,
                        "candidate": PRIVATE,
                    },
                    {
                        "bot": 65001,
                        "started": now - 5,
                        "action": "hold",
                        "status": "running",
                        "reason": PRIVATE,
                        "terminal": False,
                    },
                ],
            },
        }
    }


def github(path):
    repo = path.split("/")[2]
    if path.endswith("/git/ref/heads/main"):
        return {"ref": "refs/heads/main", "object": {"type": "commit", "sha": SHA}}
    if path.endswith(
        f"/actions/workflows/ci.yml/runs?branch=main&event=push&head_sha={SHA}&per_page=1"
    ):
        return {
            "total_count": 1,
            "workflow_runs": [
                {
                    **SUCCESS,
                    "name": "CI",
                    "head_sha": SHA,
                    "head_branch": "main",
                    "event": "push",
                    "html_url": f"https://github.com/dandpb/{repo}/actions/runs/42",
                    "id": 42,
                    "updated_at": iso(NOW - 4000),
                    "actor": PRIVATE,
                }
            ],
        }
    if path.endswith("/actions/runs/42/jobs?per_page=100"):
        return {
            "total_count": 2,
            "jobs": [
                {
                    **SUCCESS,
                    "run_id": 42,
                    "head_sha": SHA,
                    "name": "Canary quality",
                    "steps": [
                        {**SUCCESS, "name": "Require all test jobs for this revision"},
                        {**SUCCESS, "name": PRIVATE},
                    ],
                },
                {
                    "status": "completed",
                    "conclusion": "failure",
                    "run_id": 42,
                    "head_sha": SHA,
                    "name": "Build - Windows / " + PRIVATE,
                    "runner_name": PRIVATE,
                },
            ],
        }
    raise AssertionError("unexpected API path")


class FeedTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name) / "state" / "feed"
        self.now = NOW
        self.errors = io.StringIO()
        self.clock = self.enterContext(
            patch.object(eve, "time", Mock(time=lambda: self.now))
        )
        self.cli = self.enterContext(patch.object(eve, "gh_api", side_effect=github))
        self.public = self.enterContext(
            patch.object(eve, "public_api", side_effect=github)
        )
        self.s1 = self.enterContext(
            patch.object(eve, "command", side_effect=lambda *a, **kw: digest(self.now))
        )
        self.local = self.enterContext(
            patch.object(eve, "get_json", side_effect=lambda *a: track(self.now))
        )

    def collect(self, expected=0):
        with redirect_stderr(self.errors):
            code = eve.main(["--out", str(self.out)])
        self.assertEqual(code, expected, self.errors.getvalue())
        self.assertNotIn("PRIVATE", self.errors.getvalue())

    def read(self, name):
        value = (self.out / f"{name}.json").read_text(encoding="utf-8")
        self.assertNotIn("PRIVATE", value)
        parsed = json.loads(value)
        self.assertEqual(set(parsed), {"collected_at", "data"})
        return parsed

    def test_minimal_projection_and_remote_identity(self):
        self.collect()
        self.s1.assert_called_once_with(
            eve.sys.executable,
            "-B",
            str(eve.HERE / "ops-digest.py"),
            "--window",
            "45m",
            "--json",
            "--status-journal",
            str(self.out.parent / "status.jsonl"),
            timeout=45,
        )
        conn, route = self.local.call_args.args
        self.assertEqual(
            (conn.host, conn.port, route),
            ("127.0.0.1", 8092, "/api/monitor/track?bot=brain%3A65001"),
        )
        self.assertEqual(
            {p.name for p in self.out.iterdir()},
            {"digest.json", "episodes.json", "canary.json", "otclient.json"},
        )
        data = self.read("digest")["data"]
        self.assertEqual(data["verdict"], "RED")
        self.assertEqual(data["warnings"], ["brain log scan failed:", "warning"])
        self.assertEqual(data["findings"][0], digest(NOW)["findings"][0])
        self.assertEqual(data["next_actions"], ["action"])
        self.assertEqual(data["services"][1]["state"], "exited")
        self.assertEqual(data["status"], {"players_online": 5})
        game = data["logs"]["game"]
        self.assertEqual(game["census"]["counts"]["humans"], 1)
        self.assertEqual(game["save_health"], {"last_save_count": 0})
        self.assertEqual(game["log_clock"], {"skew_seconds": -456})
        self.assertEqual(
            data["grizzle_persisted"], {"id": 65001, "level": 8, "experience": 3999}
        )
        self.assertEqual(data["endpoints"], {"web": {"reachable": False}})
        episodes = self.read("episodes")["data"]["data"]["episodes"]
        self.assertEqual(episodes["recent"][0]["reason"], "route_unavailable")
        self.assertEqual(episodes["recent"][0]["xp_delta"], 0)
        self.assertIs(type(episodes["recent"][0]["xp_delta"]), int)
        self.assertIsNone(episodes["recent"][1]["reason"])
        self.assertTrue(episodes["truncated"])
        for name, repo in eve.REPOS.items():
            ci = self.read(name)["data"]["ci"]
            self.assertEqual(ci["url"], f"https://github.com/{repo}/actions/runs/42")
            self.assertEqual(ci["headSha"], SHA)
            self.assertEqual(ci["jobs"][0]["steps"][1]["name"], "other")
            self.assertEqual(
                ci["jobs"][1],
                {
                    "name": "Build - Windows",
                    "status": "completed",
                    "conclusion": "failure",
                },
            )
        self.public.assert_not_called()

    @unittest.skipUnless(os.name == "posix", "WSL file permissions")
    def test_private_parent_and_readable_bind_mount(self):
        self.collect()
        self.assertEqual(self.out.parent.stat().st_mode & 0o777, 0o700)
        self.assertEqual(self.out.stat().st_mode & 0o777, 0o755)
        for path in self.out.iterdir():
            self.assertEqual(path.stat().st_mode & 0o777, 0o644)
        for path in self.out.parent.glob(".*.json"):
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        self.out.parent.chmod(0o755)
        self.collect(2)
        self.assertEqual(self.s1.call_count, 1)

    def test_stale_or_malformed_source_removed_independently(self):
        self.collect()
        self.now += 60
        self.local.side_effect = ValueError(PRIVATE)
        self.collect(1)
        self.assertFalse((self.out / "episodes.json").exists())
        self.assertEqual(self.read("digest")["collected_at"], self.now)
        self.s1.side_effect = lambda *a, **kw: digest(self.now - 180)
        self.local.side_effect = lambda *a: track(self.now)
        self.collect(1)
        self.assertFalse((self.out / "digest.json").exists())
        self.assertEqual(self.read("episodes")["collected_at"], self.now)

    def test_red_partial_digest_is_valid_but_untrusted_fields_are_not(self):
        partial = digest(NOW)
        partial.update(status=None, grizzle_live=None, grizzle_persisted=None)
        del partial["grizzle_age_seconds"]
        projected = eve.project_digest(partial)
        self.assertEqual(projected["verdict"], "RED")
        self.assertNotIn("grizzle_live", projected)
        for invalid in (
            {"verdict": PRIVATE},
            {"generated_at": iso(NOW + 600)},
            {"compose_project": PRIVATE},
            {"simulacao": True},
            {"grizzle_persisted": {"id": 65002}},
            {"status": {"players_online": True}},
        ):
            with self.assertRaises(ValueError):
                eve.project_digest({**partial, **invalid})

    def test_wrong_bot_or_text_in_metrics_rejected(self):
        for invalid in (
            {"bot": 65002},
            {"started": NOW + 1},
            {"status": PRIVATE},
            {"xp_delta": PRIVATE},
            {"xp_delta": 0.5},
            {"defeats_delta": -1.0},
            {"defeats_delta": False},
        ):
            source = track(NOW)
            source["data"]["episodes"]["recent"][0].update(invalid)
            with self.assertRaises(ValueError):
                eve.project_episodes(source)

    def test_ci_receipt_preserves_original_time_and_rejects_tampering(self):
        self.collect()
        self.now += 299
        self.collect()
        self.assertEqual(self.cli.call_count, 6)
        self.assertEqual(self.read("canary")["collected_at"], NOW)
        (self.out / "canary.json").write_text("{}", encoding="utf-8")
        self.collect(1)
        self.assertFalse((self.out / "canary.json").exists())
        self.now += 1
        self.collect()
        self.assertEqual(self.cli.call_count, 12)
        self.assertEqual(self.read("canary")["collected_at"], self.now)

    def test_public_fallback_and_failed_attempts_are_throttled(self):
        self.cli.side_effect = FileNotFoundError(PRIVATE)
        self.collect()
        self.now += 899
        self.collect()
        self.assertEqual(self.cli.call_count, 2)
        self.assertEqual(self.public.call_count, 6)
        self.assertEqual(self.read("otclient")["collected_at"], NOW)
        self.now += 1
        self.public.side_effect = TimeoutError(PRIVATE)
        self.collect(1)
        self.now += 300
        self.collect(1)
        self.assertEqual(self.public.call_count, 8)
        self.assertFalse((self.out / "canary.json").exists())
        self.assertFalse((self.out / "otclient.json").exists())
        self.assertEqual(self.read("digest")["collected_at"], self.now)

    def test_empty_ci_list_is_distinct_from_wrong_sha_or_incomplete_results(self):
        repo = eve.REPOS["canary"]
        get = Mock(
            side_effect=[
                github(f"repos/{repo}/git/ref/heads/main"),
                {"total_count": 0, "workflow_runs": []},
            ]
        )
        self.assertEqual(eve.revision(repo, get), {"revision": SHA, "ci": None})
        for field, invalid in (
            ("head_sha", "b" * 40),
            ("html_url", PRIVATE),
            ("event", "pull_request"),
        ):

            def wrong(path, field=field, invalid=invalid):
                data = github(path)
                if "workflow_runs" in data:
                    data["workflow_runs"][0][field] = invalid
                return data

            with self.assertRaises(ValueError):
                eve.revision(repo, wrong)

        def incomplete(path):
            data = github(path)
            if "jobs" in data:
                data["total_count"] = 101
            return data

        with self.assertRaises(ValueError):
            eve.revision(repo, incomplete)

    def test_new_mariadb_step_kept_and_untrusted_control_characters_removed(self):
        step = "Verify WSL migrations and recovery on a fresh MariaDB"
        job = {
            "name": "Fast Checks / " + PRIVATE,
            **SUCCESS,
            "steps": [
                {"name": step, **SUCCESS},
                {"name": step + "\n", **SUCCESS},
            ],
        }
        result = eve.job_summary(job)
        self.assertEqual(result["name"], "Fast Checks")
        self.assertEqual([s["name"] for s in result["steps"]], [step, "other"])
        with self.assertRaises(ValueError):
            eve.decode(b'{"status":"failed","status":"completed"}')
        with self.assertRaises(ValueError):
            eve.project_digest({**digest(NOW), "verdict": "RED\n"})
        with self.assertRaises(ValueError):
            eve.project_digest(
                {**digest(NOW), "generated_at": iso(NOW).replace("T", "\x1b")}
            )

    def test_atomic_failure_does_not_leave_temporary_files(self):
        self.out.mkdir(parents=True)
        with (
            patch.object(Path, "replace", side_effect=OSError(PRIVATE)),
            self.assertRaises(OSError),
        ):
            eve.publish(self.out / "test.json", NOW, {"value": 1})
        self.assertEqual(list(self.out.iterdir()), [])


class TransportTests(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location(
            "ops_digest", Path(__file__).with_name("ops-digest.py")
        )
        self.ops = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.ops)

    def test_empty_tail_retries_and_never_confirms_zero_errors_without_logs(self):
        game = {"game": {"container": "game-test"}}
        empty = ("", "", 0)
        entry = ("2026-01-01T12:00:00Z [error] example", "", 0)
        with patch.object(self.ops, "run", side_effect=[empty, empty, entry]) as run:
            report, error = self.ops.scan_logs(game, "game", 60)
            self.assertIsNone(error)
            self.assertEqual(report["error_lines"], 1)
            self.assertEqual(
                [c.args[0][-2] for c in run.call_args_list], ["5000", "1500", "300"]
            )
        with patch.object(self.ops, "run", return_value=empty):
            report, error = self.ops.scan_logs(game, "game", 60)
            self.assertIsNone(report)
            self.assertIn("no evidence", error)

    def test_optional_eve_never_masks_a_game_outage(self):
        for service, verdict in (("eve", "AMBER"), ("game", "RED")):
            report = {
                "services": [{"service": service, "state": "exited"}],
                "status": {"players_online": 100},
                "warnings": [],
                "grizzle_live": {
                    "last_observation": datetime.now(UTC).timestamp(),
                    "xp": 100,
                    "level": 2,
                },
                "grizzle_persisted": {"experience": 100, "level": 2},
            }
            self.assertEqual(self.ops.evaluate(report)["verdict"], verdict)

    def test_gh_is_a_host_argv_and_never_a_shell_command(self):
        exe = "/test/a b/gh.exe"
        with (
            patch.dict(os.environ, CANARY_EVE_GH=exe),
            patch.object(subprocess, "run") as run,
        ):
            run.return_value.stdout = b'{"ok":true}'
            self.assertEqual(eve.gh_api("repos/a/b"), {"ok": True})
            self.assertEqual(
                run.call_args.args[0],
                (exe, "api", "--hostname", "github.com", "repos/a/b"),
            )
            self.assertFalse(run.call_args.kwargs.get("shell"))
            self.assertEqual(run.call_args.kwargs["stderr"], subprocess.DEVNULL)

    def test_public_get_has_no_credentials_and_rejects_redirect(self):
        with patch.object(eve.http.client, "HTTPSConnection") as make:
            conn = make.return_value
            response = MagicMock(status=302)
            conn.getresponse.return_value.__enter__.return_value = response
            with self.assertRaises(ValueError):
                eve.public_api("repos/a/b")
            make.assert_called_once_with("api.github.com", timeout=8)
            conn.request.assert_called_once_with(
                "GET", "/repos/a/b", headers={"User-Agent": "canary-eve-export"}
            )
            conn.close.assert_called_once()
            response.read.assert_not_called()


if __name__ == "__main__":
    unittest.main()
