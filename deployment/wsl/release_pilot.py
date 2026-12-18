"""Isolated release rehearsal on WSL. Only accepts immutable local image IDs.

prepare --images ids.json [--baseline], up-db, restore a sanitized fixture, up.
stop removes only application containers. Repeat prepare and up for a rollback.
clean also stops the disposable DB. Data and private logs stay available.
"""

import argparse
import hashlib
import json
import os
import re
import secrets
import shutil
import socketserver
import subprocess
import sys
import threading
import time
from datetime import datetime
from pathlib import Path

from release_checks import shutdown_evidence
from rsa_key import ensure_rsa_key

HERE = Path(__file__).resolve().parent
PROJECT = "canary-bots-wsl"
ROLES = ("database", "game", "web", "brain", "monitor-snapshot", "monitor")
DEFAULT_MAP = Path.home() / "canary-bots-wsl/deployment/wsl/runtime/world/otservbr.otbm"
STATE = "/var/lib/canary-brain"
SNAP = "/var/lib/canary-monitor/snapshot"
MONITOR = "/var/log/canary-monitor"
SOCKET = "/run/canary-brain-wsl"
CAMERAS = "/run/canary-public"
ROUTES = {
    17171: ("127.0.0.1", 17171),
    17172: ("127.0.0.1", 17172),
    17173: ("127.0.0.1", 7173),
    18080: ("web", 80),
    18091: ("brain", 18091),
    18092: ("monitor", 18092),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_images(images):
    require(
        isinstance(images, dict)
        and images.keys() == set(ROLES)
        and all(
            re.fullmatch("sha256:[a-f0-9]{64}", str(value)) for value in images.values()
        ),
        "Use a full local sha256 image ID for each of the six roles",
    )


def write(path, value):
    temp = path.with_suffix("." + secrets.token_hex(6))
    temp.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")
    temp.replace(path)


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def settings(baseline):
    common = {
        "mode": "active",
        "bots": [65001, 65004, 65003],
        "socket_directory": SOCKET,
        "awake_autonomy": True,
        "max_awake_bots": 6,
        "dynamic_human_party": True,
        "max_human_party_bots": 10,
    }
    server = dict(common, autonomous_bot=65001, awake_autonomy_percent=10)
    worker = dict(
        common,
        provider="fake",
        state_file=f"{STATE}/state.sqlite3",
        monthly_usd=50,
        decision_timeout=1.2,
        learning=False,
        exploration=0.15,
        operator_port=18091,
        operator_host="0.0.0.0",
        awake_model_interval_seconds=15,
    )
    if not baseline:
        worker["budget_file"] = f"{STATE}/ledger.sqlite3"
    return server, worker


def manifest(root, state):
    token = state["token"]
    prefix = "tibia-qa-" + token
    labels = {"canary.qa.pilot": token}
    baseline = state["baseline"]
    password = state["password"]
    volumes = {}
    services = {}

    def volume(key, target, mode="rw", tmpfs=None):
        key = prefix + "-" + key
        volumes[key] = {"name": key, "labels": labels}
        if tmpfs:
            volumes[key]["driver_opts"] = {
                "type": "tmpfs",
                "device": "tmpfs",
                "o": tmpfs,
            }
        return f"{key}:{target}:{mode}"

    def bind(source, target):
        return f"{root / source}:{target}:ro"

    def add(role, env, mounts, **options):
        name = prefix + "-" + role
        service = {
            "image": state["images"][role],
            "pull_policy": "never",
            "restart": "no",
            "container_name": name,
            "labels": {**labels, "canary.qa.role": role},
            "environment": env,
            "volumes": mounts,
            **options,
        }
        if role == "monitor-snapshot":
            service["network_mode"] = "none"
        else:
            service["networks"] = {prefix: {"aliases": [role]}}
        services[name] = service

    add(
        "database",
        {
            "MARIADB_PASSWORD": password,
            "MARIADB_ROOT_PASSWORD": state["root_password"],
            "MARIADB_DATABASE": "canary",
            "MARIADB_USER": "canary",
        },
        [
            volume("mysql", "/var/lib/mysql"),
            volume("shutdown", "/run/canary-shutdown", "ro"),
            bind("database-shutdown.sh", "/canary-db-stop.sh"),
        ],
        entrypoint=["/bin/bash", "/canary-db-stop.sh"],
        command=["mariadbd"],
        stop_grace_period="160s",
    )
    cameras = {} if baseline else {"CANARY_CAMERA_CATALOG": f"{CAMERAS}/cameras.json"}
    camera = (
        []
        if baseline
        else [
            volume(
                "cameras",
                CAMERAS,
                tmpfs="size=4m,mode=0755,uid=0,gid=0,noexec,nosuid,nodev",
            )
        ]
    )
    add(
        "game",
        {
            "MARIADB_PASSWORD": password,
            "GAME_PUBLIC_IP": "127.0.0.1",
            "CANARY_SHUTDOWN_LOCK": "1",
            "GAME_LOGIN_PORT": "17171",
            "GAME_PROTOCOL_PORT": "17172",
            "GAME_STATUS_PORT": "7173",
            "GAME_DISABLE_MAP_DOWNLOAD": "1",
            "GAME_DISABLE_GLOBAL_SAVE_SHUTDOWN": "1",
            "BOT_PLAYERS_ONLINE": "100",
            "BOT_POPULATION_REFERENCE_BOTS": "players@66105,65001",
            "CANARY_BRAIN_CONFIG": "/etc/canary-brain/server.json",
            **cameras,
        },
        [
            bind("config/server.json", "/etc/canary-brain/server.json"),
            bind("config/config.lua.dist", "/canary/config.lua.dist"),
            bind("canary-rsa-key.pem", "/canary/key.pem"),
            bind("world.otbm", "/canary/data-otservbr-global/world/otservbr.otbm"),
            volume("socket", SOCKET),
            volume("logs", "/canary/logs"),
            volume("authored", "/canary/data/bot/authored"),
            volume("shutdown", "/run/canary-shutdown", "ro"),
            *camera,
        ],
        stop_grace_period="120s",
    )
    add(
        "web",
        {
            "CANARY_DB_HOST": "database",
            "CANARY_DB_NAME": "canary",
            "CANARY_DB_USER": "canary",
            "CANARY_DB_PASSWORD": password,
            # The native proxy preamble must match the WSL game entrypoint.
            "CANARY_SERVER_NAME": "Canary bots with cast - WSL",
            "CANARY_SERVER_IP": "127.0.0.1",
            "CANARY_LOGIN_PORT": "17171",
            "CANARY_GAME_PORT": "17172",
            "CANARY_STATUS_PORT": "7173",
            "MYAAC_CLIENT_VERSION": "1525",
            "MYAAC_SITE_URL": "http://127.0.0.1:18080",
            "CANARY_ENABLE_MONK_CREATION": "1",
            **cameras,
        },
        [
            volume("cache", "/var/www/html/system/cache"),
            *(entry.removesuffix(":rw") + ":ro" for entry in camera),
        ],
    )
    add(
        "brain",
        {} if baseline else {"CANARY_OPERATOR_REPLAY_PORT": "18092"},
        [
            bind("config/worker.json", "/etc/canary-brain/worker.json"),
            volume("socket", SOCKET),
            volume("brain", STATE),
        ],
    )
    locked = {
        "read_only": True,
        "cap_drop": ["ALL"],
        "security_opt": ["no-new-privileges:true"],
    }
    ledger = [] if baseline else ["--ledger", f"{SNAP}/ledger.sqlite3"]
    sources = [] if baseline else ["--sources", f"{MONITOR}/snapshot-sources.json"]
    add(
        "monitor-snapshot",
        {},
        [
            volume("brain", STATE),
            volume("snapshot", SNAP, tmpfs="size=160m,mode=0700"),
            bind("monitor", MONITOR),
        ],
        entrypoint=["python", "-m", "canary_brain.monitor_snapshot"],
        command=[f"{STATE}/state.sqlite3", f"{SNAP}/state.sqlite3", *sources, *ledger],
        **locked,
    )
    add(
        "monitor",
        {},
        [
            volume("brain", STATE, "ro"),
            volume("snapshot", SNAP, "ro", tmpfs="size=160m,mode=0700"),
            volume("history", "/var/lib/canary-monitor/history"),
            volume("authored", "/var/lib/canary-authored", "ro"),
            bind("monitor", MONITOR),
        ],
        command=[
            "--host",
            "0.0.0.0",
            "--port",
            "18092",
            "--state",
            f"{SNAP}/state.sqlite3",
            *ledger,
            "--snapshot-max-age",
            "30",
            "--history",
            "/var/lib/canary-monitor/history/paths.sqlite3",
            "--hunt-catalog",
            "/var/lib/canary-authored/hunt_scripts.csv",
            "--replay",
            f"{STATE}/replay-qa.sqlite3",
            "--worker-config",
            f"{MONITOR}/worker-public.json",
            "--game-config",
            f"{MONITOR}/server-public.json",
            "--game-logs",
            f"{MONITOR}/population.log",
            "--game-status-host",
            "game",
            "--world-map-url",
            "http://web/index.php/worldmap?data=1",
            "--cast-endpoint",
            "http://web/login.php",
            "--supervision-url",
            "http://127.0.0.1:18091/",
        ],
        **locked,
    )
    return {
        "name": PROJECT,
        "services": services,
        "volumes": volumes,
        "networks": {
            prefix: {
                "name": prefix,
                "driver": "bridge",
                "internal": True,
                "labels": labels,
            }
        },
    }


def docker_env():
    return {
        "PATH": os.environ["PATH"],
        "HOME": os.environ["HOME"],
        "COMPOSE_IGNORE_ORPHANS": "true",
        "COMPOSE_DISABLE_ENV_FILE": "1",
    }


def docker(*args, timeout=90, check=True):
    result = subprocess.run(
        ["docker", *args],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        check=False,
        env=docker_env(),
        timeout=timeout,
    )
    if check and result.returncode:
        raise RuntimeError(
            f"Docker {args[0]} failed ({result.returncode}): {result.stderr.strip()[-500:]}"
        )
    return result.stdout.strip() if check else result.returncode == 0


def wait_for(check, label, timeout=90):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= deadline:
            raise TimeoutError(label)
        time.sleep(1)


def validate_rendered(expected, rendered):
    (prefix,) = expected["networks"]
    require(
        rendered["name"] == PROJECT
        and rendered["services"].keys() == expected["services"].keys(),
        "Unexpected project or services",
    )
    require(
        rendered["networks"].keys() == {prefix}
        and all(
            rendered["networks"][prefix].get(k) == v
            for k, v in expected["networks"][prefix].items()
        ),
        "Private network required",
    )
    require(
        rendered["volumes"].keys() == expected["volumes"].keys(), "Unexpected volume"
    )
    require(
        not rendered["networks"][prefix].get("external"), "External network not allowed"
    )
    for name, v in expected["volumes"].items():
        actual = rendered["volumes"][name]
        require(
            not actual.get("external")
            and actual.get("driver", "local") == "local"
            and actual.get("driver_opts") == v.get("driver_opts")
            and all(actual.get(k) == value for k, value in v.items()),
            "Unexpected volume definition",
        )
    for name, s in expected["services"].items():
        actual = rendered["services"][name]
        for key in (
            "image",
            "container_name",
            "labels",
            "entrypoint",
            "command",
            "network_mode",
            "networks",
            "environment",
        ):
            require(
                actual.get(key, {} if key == "environment" else None) == s.get(key),
                f"Invalid {name} {key}",
            )
        require(
            not any(
                actual.get(k)
                for k in (
                    "privileged",
                    "ports",
                    "devices",
                    "extra_hosts",
                    "env_file",
                    "build",
                    "volumes_from",
                )
            ),
            "Unsafe service",
        )
        require(
            all(
                v["type"] == ("bind" if v["source"].startswith("/") else "volume")
                for v in actual["volumes"]
            ),
            "Invalid mount type",
        )
        mounts = {
            (v["source"], v["target"], "ro" if v.get("read_only") else "rw")
            for v in actual["volumes"]
        }
        require(
            mounts == {tuple(v.split(":")) for v in s["volumes"]}, "Unexpected mount"
        )


def lua_config():
    # Start from the distribution defaults. Never copy a live Lua configuration.
    return (
        (HERE.parents[1] / "config.lua.dist").read_text(encoding="utf-8")
        + """
toggleDownloadMap = false
globalServerSaveShutdown = false
botAuditEnabled = true
botAuditKinds = "wake,hib"
botAuditWatch = "*"
"""
    )


# Docker Desktop ignores published ports on an internal network. A loopback
# listener with fixed routes forwards bytes through the QA game's namespace,
# never attaching the stack to a second network or exposing the DB.
BRIDGE = """
import os, select, socket, sys
with socket.create_connection((sys.argv[1],int(sys.argv[2])),timeout=4) as peer:
    peer.settimeout(60)
    while True:
        ready=select.select([0,peer],[],[],60)[0]
        if not ready:
            break
        if peer in ready:
            chunk=peer.recv(65536)
            if not chunk:
                break
            sys.stdout.buffer.write(chunk)
            sys.stdout.buffer.flush()
        if 0 in ready:
            chunk=os.read(0,65536)
            if not chunk:
                break
            peer.sendall(chunk)
"""


# The monitor mounts the worker volume read-only. Unlike the live state, the
# synthetic recording has no writer to maintain SQLite's WAL index. Finalize
# this fixture alone so even the older replay reader can open it read-only.
DEMO_REPLAY = """
import sqlite3
from contextlib import closing
from pathlib import Path
import sys

from canary_brain.benchmark import demo
p=Path(sys.argv[1])
if not p.exists():
    demo(p)
with closing(sqlite3.connect(p, isolation_level=None)) as db:
    if db.execute("PRAGMA journal_mode=DELETE").fetchone() != ("delete",):
        raise RuntimeError("Could not finalize QA recording")
"""


class Proxy(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


class Tunnel(socketserver.BaseRequestHandler):
    def handle(self):
        host, port = self.server.target
        subprocess.run(
            [
                "docker",
                "exec",
                "-i",
                self.server.game,
                "python3",
                "-I",
                "-B",
                "-c",
                BRIDGE,
                host,
                str(port),
            ],
            stdin=self.request,
            stdout=self.request,
            stderr=subprocess.DEVNULL,
            env=docker_env(),
            check=False,
        )


def relay(root, game, lease):
    import contextlib

    with contextlib.ExitStack() as stack:
        for outer, target in ROUTES.items():
            server = stack.enter_context(Proxy(("127.0.0.1", outer), Tunnel))
            server.target = target
            server.game = game
            threading.Thread(
                target=server.serve_forever, args=(0.1,), daemon=True
            ).start()
            stack.callback(server.shutdown)
        write(root / "listening.json", lease)
        try:
            while read(root / "lease.json") == lease:
                time.sleep(0.25)
        finally:
            write(root / "listening.json", None)


def mount_source(mount, expected):
    if mount["Type"] == "volume":
        return mount["Name"]
    require(mount["Type"] == "bind", "Unexpected Docker mount")
    actual = mount["Source"]
    # The WSL Docker Desktop integration can map a bind source to
    # sha256(absolute Linux path). No other rewritten source is accepted.
    path = expected[mount["Destination"]]
    digest = hashlib.sha256(path.encode()).hexdigest()
    if (
        actual
        == f"/run/desktop/mnt/host/wsl/docker-desktop-bind-mounts/Ubuntu/{digest}"
    ):
        return path
    return actual


class Pilot:
    def __init__(self, root, state):
        self.root = root
        require(
            re.fullmatch("[0-9a-f]{16}", state["token"])
            and type(state["baseline"]) is bool,
            "Invalid pilot state",
        )
        require(
            all(
                re.fullmatch("[0-9a-f]{48}", state[k])
                for k in ["password", "root_password"]
            ),
            "Invalid database state",
        )
        check_images(state["images"])
        self.state = state
        self.prefix = "tibia-qa-" + state["token"]
        self.filter = "label=canary.qa.pilot=" + state["token"]
        self.spec = manifest(root, state)

    def compose(self, *args):
        return docker(
            "compose",
            "-p",
            PROJECT,
            "--env-file",
            "/dev/null",
            "-f",
            str(self.root / "compose.json"),
            *args,
        )

    def ids(self):
        ids = docker(
            "ps", "-a", "--no-trunc", "--filter", self.filter, "-q"
        ).splitlines()
        result = {}
        for row in json.loads(docker("inspect", *ids)) if ids else []:
            labels = row["Config"]["Labels"]
            role = labels["canary.qa.role"]
            name = self.prefix + "-" + role
            require(
                role in ROLES
                and role not in result
                and row["Name"] == "/" + name
                and row["Image"] == self.state["images"][role]
                and labels["com.docker.compose.project"] == PROJECT
                and labels["com.docker.compose.service"] == name
                and labels["canary.qa.pilot"] == self.state["token"],
                "Foreign container in pilot",
            )
            result[role] = row["Id"]
        return result

    def check_resources(self):
        networks = docker(
            "network",
            "ls",
            "--filter",
            "name=^" + self.prefix + "$",
            "--no-trunc",
            "-q",
        ).splitlines()
        for network in networks:
            entry = json.loads(docker("network", "inspect", network))[0]
            require(
                entry["Internal"]
                and entry["Driver"] == "bridge"
                and entry["Labels"].get("canary.qa.pilot") == self.state["token"]
                and entry["Name"] == self.prefix
                and set(entry["Containers"]) <= set(self.ids().values()),
                "Unexpected network",
            )
        allowed = manifest(self.root, {**self.state, "baseline": False})["volumes"]
        volumes = docker(
            "volume", "ls", "--filter", "name=^" + self.prefix + "-", "-q"
        ).splitlines()
        for volume in (
            json.loads(docker("volume", "inspect", *volumes)) if volumes else []
        ):
            require(
                volume["Labels"].get("canary.qa.pilot") == self.state["token"]
                and volume["Driver"] == "local"
                and (volume["Options"] or {})
                == allowed[volume["Name"]].get("driver_opts", {}),
                "Unexpected volume",
            )
        return networks

    def validate(self):
        require(read(self.root / "compose.json") == self.spec, "Manifest changed")
        for path, value in zip(("server", "worker"), settings(self.state["baseline"])):
            require(
                read(self.root / "config" / (path + ".json")) == value,
                "Unexpected pilot config",
            )
        require(
            (self.root / "config/config.lua.dist").read_text(encoding="utf-8")
            == lua_config(),
            "Lua config changed",
        )
        for path in (
            self.root / "config",
            self.root / "monitor",
            self.root / "canary-rsa-key.pem",
            self.root / "canary-rsa-public.pem",
            self.root / "world.otbm",
            self.root / "database-shutdown.sh",
            *(self.root / "config").iterdir(),
        ):
            require(path.resolve() == path and path.exists(), "Unexpected bind path")
        require(
            (self.root / "database-shutdown.sh").read_bytes()
            == (HERE / "database-shutdown.sh").read_bytes(),
            "Unexpected database entrypoint",
        )
        validate_rendered(
            self.spec, json.loads(self.compose("config", "--format", "json"))
        )
        self.check_resources()

    def start(self, role):
        name = self.prefix + "-" + role
        require(role not in self.ids(), "Already created")
        self.compose(
            "up",
            "--no-start",
            "--no-recreate",
            "--no-deps",
            "--no-build",
            "--pull",
            "never",
            name,
        )
        cid = self.ids()[role]
        row = json.loads(docker("inspect", cid))[0]
        mode = "none" if role == "monitor-snapshot" else self.prefix
        require(
            row["HostConfig"]["NetworkMode"] == mode
            and not row["HostConfig"]["PortBindings"]
            and not row["HostConfig"]["Privileged"],
            "Unexpected network mode",
        )
        expected = {tuple(v.split(":")) for v in self.spec["services"][name]["volumes"]}
        sources = {target: source for source, target, _ in expected}
        mounts = {
            (mount_source(m, sources), m["Destination"], "rw" if m["RW"] else "ro")
            for m in row["Mounts"]
        }
        require(mounts == expected, "Unexpected container mounts")
        self.check_resources()
        docker("start", cid)
        return cid

    def up_db(self):
        self.validate()
        require(not self.ids(), "Pilot already running")
        try:
            cid = self.start("database")
            wait_for(
                lambda: docker(
                    "exec",
                    cid,
                    "healthcheck.sh",
                    "--connect",
                    "--innodb_initialized",
                    check=False,
                ),
                "MariaDB bootstrap",
            )
        except BaseException:
            self.stop(True, False)
            raise

    def up(self):
        self.validate()
        ids = self.ids()
        require(
            ids.keys() == {"database"}
            and docker(
                "exec",
                ids["database"],
                "healthcheck.sh",
                "--connect",
                "--innodb_initialized",
                check=False,
            ),
            "Start QA database and restore the fixture first",
        )
        try:
            game = self.start("game")

            def ready(role, cid, *command):
                require(
                    docker("inspect", "--format", "{{.State.Running}}", cid) == "true",
                    role + " stopped during startup",
                )
                return docker("exec", cid, *command, timeout=12, check=False)

            def wait_port(role, cid, port):
                probe = (
                    "import socket; socket.create_connection(('127.0.0.1',"
                    + str(port)
                    + "),3).close()"
                )
                wait_for(
                    lambda: ready(role, cid, "python3", "-B", "-c", probe),
                    role + " port",
                    600 if role == "game" else 90,
                )

            wait_port("game", game, 7173)
            web = self.start("web")
            brain = self.start("brain")
            wait_port("brain", brain, 18091)
            docker(
                "exec",
                brain,
                "python",
                "-B",
                "-c",
                DEMO_REPLAY,
                f"{STATE}/replay-qa.sqlite3",
            )
            snapshot = self.start("monitor-snapshot")
            files = (
                ["state.sqlite3"]
                if self.state["baseline"]
                else ["state.sqlite3", "ledger.sqlite3"]
            )
            probe = f"from pathlib import Path; assert all((Path('{SNAP}')/f).is_file() for f in {files!r})"
            wait_for(
                lambda: ready(
                    "monitor-snapshot", snapshot, "python", "-B", "-c", probe
                ),
                "Snapshot publication",
            )
            monitor = self.start("monitor")
            wait_port("monitor", monitor, 18092)
            wait_for(
                lambda: ready(
                    "web", web, "curl", "-fsS", "--max-time", "5", "http://127.0.0.1/"
                ),
                "Website",
            )
            self.check_resources()
            lease = secrets.token_hex(16)
            write(self.root / "lease.json", lease)
            write(self.root / "listening.json", None)
            with (self.root / "logs/relay.log").open("ab") as out:
                child = subprocess.Popen(
                    [
                        sys.executable,
                        "-B",
                        str(Path(__file__).resolve()),
                        "--root",
                        str(self.root),
                        "_relay",
                        lease,
                    ],
                    stdin=subprocess.DEVNULL,
                    stdout=out,
                    stderr=out,
                    start_new_session=True,
                    env=docker_env(),
                )

            def listening():
                require(
                    child.poll() is None, "Loopback relay failed, see logs/relay.log"
                )
                return read(self.root / "listening.json") == lease

            wait_for(listening, "Loopback relay", 20)
        except BaseException:
            self.stop(True, False)
            raise

    def stop(self, clean=False, check_save=True):
        issues = []
        if (self.root / "lease.json").exists():
            write(self.root / "lease.json", None)
            try:
                wait_for(
                    lambda: read(self.root / "listening.json") is None,
                    "Relay shutdown",
                    10,
                )
            except (OSError, TimeoutError) as error:
                issues.append(str(error))
        ids = self.ids()
        for role in reversed(ROLES if clean else ROLES[1:]):
            cid = ids.get(role)
            if not cid:
                continue
            try:
                requested = None
                if (
                    role == "game"
                    and check_save
                    and docker("inspect", "--format", "{{.State.Running}}", cid)
                    == "true"
                ):
                    requested = time.time()
                    docker("kill", "--signal=SIGTERM", cid)
                    wait_for(
                        lambda cid=cid: (
                            docker("inspect", "--format", "{{.State.Running}}", cid)
                            == "false"
                        ),
                        "Game save pending",
                        180,
                    )
                else:
                    grace = 8 if role in ("monitor", "monitor-snapshot") else 180
                    docker("stop", "--time", str(grace), cid, timeout=grace + 20)
                target = self.root / "logs" / f"{role}-{cid[:12]}.log"
                with target.open("wb") as out:
                    subprocess.run(
                        ["docker", "logs", "--timestamps", "--tail", "5000", cid],
                        env=docker_env(),
                        stdout=out,
                        stderr=subprocess.STDOUT,
                        timeout=20,
                        check=True,
                    )
                if role == "game" and check_save:
                    logs = target.read_text(encoding="utf-8", errors="replace")
                    state = json.loads(
                        docker("inspect", "--format", "{{json .State}}", cid)
                    )
                    require(
                        isinstance(state, dict)
                        and isinstance(state.get("StartedAt"), str),
                        "Missing game start evidence",
                    )
                    started = datetime.fromisoformat(state["StartedAt"]).timestamp()
                    shutdown_evidence(
                        logs, after=max(requested or started, started), state=state
                    )
                docker("rm", cid)
            except (
                OSError,
                ValueError,
                RuntimeError,
                subprocess.SubprocessError,
            ) as error:
                issues.append(str(error))
                if role == "game" and check_save:
                    break  # Preserve DB access for a pending save.
        remaining = self.ids()
        if clean and not remaining:
            for network in self.check_resources():
                docker("network", "rm", network)
        require(
            not issues and set(remaining) <= (set() if clean else {"database"}),
            ", ".join(issues) or "Pilot cleanup incomplete",
        )


def publish_monitor(root):
    # The two unprivileged readers see only this read-only bind. Keep the
    # parent private while permitting traversal by the container user.
    public = root / "monitor"
    public.chmod(0o755)
    (public / "population.log").touch(exist_ok=True)
    (public / "population.log").chmod(0o644)
    subprocess.run(
        [
            sys.executable,
            "-B",
            str(HERE / "monitor-population.py"),
            "--directory",
            str(public),
            "--prepare",
        ],
        check=True,
    )


def prepare(root, images, baseline, world):
    check_images(images)
    local = json.loads(docker("image", "inspect", *set(images.values())))
    require({row["Id"] for row in local} == set(images.values()), "Missing local image")
    if (root / "state.json").exists():
        old = Pilot(root, read(root / "state.json"))
        require(
            set(old.ids()) <= {"database"}, "Stop applications before switching images"
        )
        require(
            old.state["images"]["database"] == images["database"],
            "Database must stay pinned",
        )
        state = {**old.state, "images": images, "baseline": baseline}
    else:
        require(
            not any(p.name != ".lock" for p in root.iterdir()),
            "Use a fresh private directory",
        )
        state = {
            "token": secrets.token_hex(8),
            "images": images,
            "baseline": baseline,
            "password": secrets.token_hex(24),
            "root_password": secrets.token_hex(24),
        }
        require(
            world.is_file() and world.suffix == ".otbm" and not world.is_symlink(),
            "Expected a regular map file",
        )
        shutil.copyfile(world, root / "world.otbm")
        shutil.copyfile(HERE / "database-shutdown.sh", root / "database-shutdown.sh")
        for dirname in ("config", "monitor", "logs"):
            (root / dirname).mkdir()

    ensure_rsa_key(root / "canary-rsa-key.pem", root / "canary-rsa-public.pem")

    pilot = Pilot(root, state)
    for name, value in zip(("server", "worker"), settings(baseline)):
        write(root / "config" / (name + ".json"), value)
    (root / "config/config.lua.dist").write_text(lua_config(), encoding="utf-8")
    publish_monitor(root)
    write(root / "compose.json", pilot.spec)
    write(root / "state.json", state)
    pilot.validate()
    return pilot


def main():
    import fcntl

    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    commands = parser.add_subparsers(dest="action", required=True)
    prep = commands.add_parser("prepare")
    prep.add_argument("--images", type=Path, required=True)
    prep.add_argument("--baseline", action="store_true")
    prep.add_argument("--map", type=Path, default=DEFAULT_MAP)
    for command in ("ids", "status", "up-db", "up", "stop", "clean"):
        commands.add_parser(command)
    commands.add_parser("_relay").add_argument("lease")
    args = parser.parse_args()
    root = args.root
    require(
        root.is_absolute()
        and root == root.resolve()
        and root.is_relative_to(Path.home() / ".local/state")
        and re.fullmatch("[a-zA-Z0-9_./-]+", str(root)),
        "Provide a dedicated private WSL state directory",
    )
    if args.action == "prepare":
        root.mkdir(parents=True, exist_ok=True, mode=0o700)
    require(
        root.stat().st_uid == os.getuid() and not root.stat().st_mode & 0o077,
        "Directory must be private",
    )
    require(
        not any(p.is_symlink() for p in root.rglob("*")), "No symlinks allowed in pilot"
    )
    if args.action == "_relay":
        pilot = Pilot(root, read(root / "state.json"))
        require(read(root / "lease.json") == args.lease, "Expired relay lease")
        return relay(root, pilot.ids()["game"], args.lease)
    with (root / ".lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if args.action == "prepare":
            pilot = prepare(root, read(args.images), args.baseline, args.map)
        else:
            pilot = Pilot(root, read(root / "state.json"))
        if args.action == "up-db":
            pilot.up_db()
        elif args.action == "up":
            pilot.up()
        elif args.action in ("stop", "clean"):
            pilot.stop(args.action == "clean")
        if args.action == "status":
            print(
                json.dumps(
                    {
                        k: docker("inspect", "--format", "{{.State.Status}}", v)
                        for k, v in pilot.ids().items()
                    }
                )
            )
        else:
            print(json.dumps(pilot.ids()))


if __name__ == "__main__":
    main()
