"""Offline tests for WSL release rehearsal isolation."""

import socket
import sqlite3
import subprocess
import sys
import threading
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
from unittest.mock import Mock

import pytest
import release_pilot as qa


def make_pilot(root, baseline=False):
    return qa.Pilot(
        root,
        {
            "token": "0123456789abcdef",
            "images": {k: "sha256:" + str(n) * 64 for n, k in enumerate(qa.ROLES)},
            "baseline": baseline,
            "password": "0" * 48,
            "root_password": "1" * 48,
        },
    )


def normalized(spec):
    result = deepcopy(spec)
    for service in result["services"].values():
        mounts = []
        for volume in service["volumes"]:
            source, target, mode = volume.split(":")
            mounts.append(
                {
                    "type": "bind" if source.startswith("/") else "volume",
                    "source": source,
                    "target": target,
                    "read_only": mode == "ro",
                }
            )
        service["volumes"] = mounts
    return result


@pytest.mark.parametrize("baseline", [False, True])
def test_private_stack_and_routes(tmp_path, baseline):
    pilot = make_pilot(tmp_path, baseline)
    spec = pilot.spec
    prefix = pilot.prefix
    web = spec["services"][prefix + "-web"]["environment"]
    assert web["CANARY_SERVER_NAME"] == "Canary bots with cast - WSL"
    assert spec["name"] == "canary-bots-wsl"
    assert set(spec["networks"]) == {prefix}
    assert spec["networks"][prefix]["internal"] is True
    assert set(spec["services"]) == {prefix + "-" + role for role in qa.ROLES}
    assert set(qa.ROUTES) == {17171, 17172, 17173, 18080, 18091, 18092}
    assert all(
        h in {"127.0.0.1", "web", "brain", "monitor"} and p != 3306
        for h, p in qa.ROUTES.values()
    )
    for name, service in spec["services"].items():
        role = service["labels"]["canary.qa.role"]
        assert service["labels"]["canary.qa.pilot"] == pilot.state["token"]
        assert service["container_name"] == name == prefix + "-" + role
        assert not {"ports", "build", "env_file"}.intersection(service)
        assert service["image"] == pilot.state["images"][role]
        if role == "monitor-snapshot":
            assert service["network_mode"] == "none"
        else:
            assert service["networks"] == {prefix: {"aliases": [role]}}
        for mount in service["volumes"]:
            source = mount.split(":")[0]
            if source.startswith("/"):
                assert Path(source).is_relative_to(tmp_path)
                assert mount.endswith(":ro")
            else:
                assert spec["volumes"][source]["name"] == source and source.startswith(
                    prefix + "-"
                )
    game = spec["services"][prefix + "-game"]["environment"]
    game_mounts = spec["services"][prefix + "-game"]["volumes"]
    web = spec["services"][prefix + "-web"]["environment"]
    assert (
        game["BOT_PLAYERS_ONLINE"] == "100"
        and game["BOT_POPULATION_REFERENCE_BOTS"] == "players@66105,65001"
    )
    assert game["GAME_LOGIN_PORT"] == web["CANARY_LOGIN_PORT"] == "17171"
    assert game["GAME_PROTOCOL_PORT"] == web["CANARY_GAME_PORT"] == "17172"
    assert game["GAME_PUBLIC_IP"] == web["CANARY_SERVER_IP"] == "127.0.0.1"
    assert f"{tmp_path}/canary-rsa-key.pem:/canary/key.pem:ro" in game_mounts
    assert game["GAME_DISABLE_MAP_DOWNLOAD"] == "1"
    assert (
        game["MARIADB_PASSWORD"] == web["CANARY_DB_PASSWORD"] == pilot.state["password"]
    )
    server, worker = qa.settings(baseline)
    assert server["autonomous_bot"] == 65001 and 65001 in worker["bots"]
    assert (
        worker["provider"] == "fake"
        and "credential_file" not in worker
        and "gateway" not in worker
    )
    assert worker["dynamic_human_party"] is server["dynamic_human_party"] is True
    assert worker["operator_port"] == 18091
    assert ("budget_file" in worker) == (not baseline)
    assert (
        ("CANARY_CAMERA_CATALOG" in game)
        == ("CANARY_CAMERA_CATALOG" in web)
        == (not baseline)
    )
    assert (prefix + "-cameras" in spec["volumes"]) == (not baseline)
    assert (
        "CANARY_OPERATOR_REPLAY_PORT"
        in spec["services"][prefix + "-brain"]["environment"]
    ) == (not baseline)
    for role in ("monitor", "monitor-snapshot"):
        assert ("--ledger" in spec["services"][prefix + "-" + role]["command"]) == (
            not baseline
        )
    if not baseline:
        assert (
            prefix + "-cameras:/run/canary-public:ro"
            in spec["services"][prefix + "-web"]["volumes"]
        )
        assert (
            prefix + "-cameras:/run/canary-public:rw"
            in spec["services"][prefix + "-game"]["volumes"]
        )
    qa.validate_rendered(spec, normalized(spec))


@pytest.mark.parametrize(
    "field",
    [
        "alias",
        "mode",
        "ports",
        "extra",
        "db",
        "mount",
        "rw",
        "env",
        "image",
        "volume",
        "internal",
        "build",
        "project",
    ],
)
def test_rejects_altered_compose_before_start(tmp_path, field):
    pilot = make_pilot(tmp_path)
    result = normalized(pilot.spec)
    prefix = pilot.prefix
    game = result["services"][prefix + "-game"]
    if field == "alias":
        game["networks"][prefix]["aliases"] = ["database"]
    if field == "mode":
        game["network_mode"] = "host"
    if field == "ports":
        game["ports"] = ["7172:7172"]
    if field == "extra":
        result["services"]["unrelated"] = {}
    if field == "db":
        result["volumes"][prefix + "-mysql"]["name"] = "canary-bots-wsl_database-seeded"
    if field == "volume":
        result["volumes"][prefix + "-mysql"]["driver_opts"] = {
            "device": "/var/lib/mysql"
        }
    if field == "mount":
        game["volumes"][0]["source"] = (
            "/home/daniel/canary-bots-wsl/deployment/wsl/runtime/config/server.json"
        )
    if field == "rw":
        game["volumes"][0]["read_only"] = False
    if field == "env":
        game["environment"]["GAME_PROTOCOL_PORT"] = "7172"
    if field == "image":
        game["image"] = "game:latest"
    if field == "internal":
        result["networks"][prefix]["internal"] = False
    if field == "build":
        game["build"] = {"context": "/tmp"}
    if field == "project":
        result["name"] = "other"
    with pytest.raises(ValueError):
        qa.validate_rendered(pilot.spec, result)


def test_only_full_image_ids():
    with pytest.raises(ValueError):
        qa.check_images({})
    with pytest.raises(ValueError):
        qa.check_images({k: "sha256:" + "a" * 12 for k in qa.ROLES})
    with pytest.raises(ValueError):
        qa.check_images({k: "latest" for k in qa.ROLES})


def test_finalizes_both_new_and_existing_replays_for_read_only_monitor(tmp_path):
    fixture = tmp_path / "replay-qa.sqlite3"
    package = tmp_path / "canary_brain"
    package.mkdir()
    (package / "__init__.py").touch()
    (package / "benchmark.py").write_text(
        """
import sqlite3
def demo(path):
    assert not path.exists()
    db=sqlite3.connect(path)
    db.execute("PRAGMA journal_mode=WAL")
    db.execute("PRAGMA user_version=1")
    db.close()
""",
        encoding="utf-8",
    )
    for previous in (False, True):
        if previous:
            db = sqlite3.connect(fixture)
            db.execute("PRAGMA journal_mode=WAL")
            db.close()
        subprocess.run(
            [sys.executable, "-B", "-c", qa.DEMO_REPLAY, str(fixture)],
            cwd=tmp_path,
            check=True,
        )
        db = sqlite3.connect(fixture.as_uri() + "?mode=ro", uri=True)
        try:
            assert db.execute("PRAGMA journal_mode").fetchone() == ("delete",)
            assert db.execute("PRAGMA user_version").fetchone() == (1,)
        finally:
            db.close()


@pytest.mark.skipif(sys.platform != "linux", reason="WSL mode bits")
def test_public_monitor_files_after_initial_prepare_and_retry(tmp_path):
    tmp_path.chmod(0o700)
    config = tmp_path / "config"
    config.mkdir(mode=0o700)
    public = tmp_path / "monitor"
    public.mkdir(mode=0o700)
    for baseline in (True, False):
        server, worker = qa.settings(baseline)
        qa.write(config / "server.json", server)
        qa.write(config / "worker.json", worker)
        public.chmod(0o700)
        if (public / "population.log").exists():
            (public / "population.log").chmod(0o600)
        qa.publish_monitor(tmp_path)
        assert public.stat().st_mode & 0o777 == 0o755
        assert all(path.stat().st_mode & 0o777 == 0o644 for path in public.iterdir())
        assert tmp_path.stat().st_mode & 0o777 == 0o700
        assert config.stat().st_mode & 0o777 == 0o700


def test_desktop_rewritten_bind_must_match_exact_hash():
    source = "/home/qa/isolated/config/server.json"
    destination = "/etc/canary-brain/server.json"
    mount = {
        "Type": "bind",
        "Source": "/run/desktop/mnt/host/wsl/docker-desktop-bind-mounts/Ubuntu/"
        + sha256(source.encode()).hexdigest(),
        "Destination": destination,
    }
    assert qa.mount_source(mount, {destination: source}) == source
    assert qa.mount_source(mount, {destination: source + ".other"}) != source + ".other"


def test_rejects_foreign_container_before_stop(tmp_path, monkeypatch):
    pilot = make_pilot(tmp_path)
    inspect = [
        {
            "Id": "f" * 64,
            "Name": "/canary-bots-wsl-game-1",
            "Config": {"Labels": {"canary.qa.role": "game"}},
        }
    ]
    fake = Mock(side_effect=["f" * 64, qa.json.dumps(inspect)])
    monkeypatch.setattr(qa, "docker", fake)
    with pytest.raises(ValueError):
        pilot.stop(clean=True)
    assert [call.args[0] for call in fake.call_args_list] == ["ps", "inspect"]


@pytest.mark.parametrize(
    "running,signal,failed,accepted",
    [
        (False, False, True, False),
        (False, False, False, False),
        (False, True, True, False),
        (False, True, False, True),
        (True, True, False, False),
    ],
)
def test_stop_requires_latest_shutdown_save(
    tmp_path, monkeypatch, running, signal, failed, accepted
):
    pilot = make_pilot(tmp_path)
    (tmp_path / "logs").mkdir()
    pilot.ids = Mock(
        side_effect=[{"game": "a" * 64, "database": "b" * 64}, {"database": "b" * 64}]
    )
    logs = (
        "2026-12-12T09:59:59Z SIGTERM received, shutting game server down...\n"
        if signal
        else ""
    )
    logs += (
        "2026-12-12T10:00:00Z Server saved 100 players in 350 milliseconds\n"
        "2026-12-12T10:00:01Z [BotEngine] saveAllStates: saved 100 bot states\n"
    )
    if failed:
        logs += "2026-12-12T11:00:00Z Server save completed with 1 failed writes\n"
    state = qa.json.dumps(
        {
            "StartedAt": "2026-12-12T09:00:00Z",
            "Running": False,
            "ExitCode": 0,
            "OOMKilled": False,
        }
    )
    calls = ["true", "ok", "false", state] if running else ["false", "ok", state]
    fake = Mock(side_effect=[*calls, "ok"])
    monkeypatch.setattr(qa, "docker", fake)
    monkeypatch.setattr(qa.time, "time", lambda: 1797090000)
    monkeypatch.setattr(
        qa.subprocess,
        "run",
        lambda args, **options: options["stdout"].write(logs.encode()),
    )
    if accepted:
        pilot.stop()
    else:
        with pytest.raises(ValueError, match="unconfirmed"):
            pilot.stop()
    assert any(c.args[0] == "rm" for c in fake.call_args_list) == accepted


def test_automatic_cleanup_on_bootstrap_error(tmp_path, monkeypatch):
    pilot = make_pilot(tmp_path)
    pilot.validate = Mock()
    pilot.ids = Mock(return_value={})
    pilot.start = Mock(side_effect=RuntimeError("failed startup"))
    pilot.stop = Mock()
    with pytest.raises(RuntimeError, match="failed startup"):
        pilot.up_db()
    pilot.stop.assert_called_once_with(True, False)
    pilot.ids.return_value = {"database": "b" * 64}
    pilot.stop.reset_mock()
    monkeypatch.setattr(qa, "docker", Mock(return_value=True))
    with pytest.raises(RuntimeError, match="failed startup"):
        pilot.up()
    pilot.stop.assert_called_once_with(True, False)


@pytest.mark.skipif(
    sys.platform != "linux", reason="WSL relay uses Linux stdio sockets"
)
def test_tunnel_relays_native_challenge_before_first_request():
    def serve():
        with listener.accept()[0] as connection:
            connection.settimeout(3)
            connection.sendall(b"\x00challenge")
            connection.sendall(connection.recv(1024))

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        client, stdio = socket.socketpair()
        with (
            client,
            stdio,
            subprocess.Popen(
                [
                    sys.executable,
                    "-I",
                    "-B",
                    "-c",
                    qa.BRIDGE,
                    "127.0.0.1",
                    str(listener.getsockname()[1]),
                ],
                stdin=stdio,
                stdout=stdio,
            ) as child,
        ):
            client.settimeout(5)
            assert client.recv(64) == b"\x00challenge"
            client.sendall(b"\x06\x00\xff\xffinfo")
            assert client.recv(64) == b"\x06\x00\xff\xffinfo"
            assert child.wait(timeout=5) == 0
        thread.join(timeout=5)
