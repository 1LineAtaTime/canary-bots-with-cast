"""Recover the existing Canary containers after Docker Desktop boots."""

import json
import logging
import socket
import subprocess
import time
from logging.handlers import RotatingFileHandler
from pathlib import Path
from urllib.request import urlopen

log = logging.getLogger(__name__)
PROJECT = "canary-bots-wsl"
DOCKER = ("/usr/bin/docker", "--host", "unix:///var/run/docker.sock")
DEPENDENCIES = {
    "database": (),
    "litellm-db": (),
    "litellm-redis": (),
    "game": ("database",),
    "web": ("database",),
    "litellm": ("litellm-db", "litellm-redis"),
    "litellm-decisions": (),
    "brain": ("game",),
    "monitor-snapshot": ("brain",),
    "monitor": ("monitor-snapshot",),
    "eve": ("monitor",),
}


def docker(*args):
    return subprocess.run(
        [*DOCKER, *args], capture_output=True, text=True, timeout=35, check=False
    )


def inspect_project():
    result = docker(
        "ps",
        "-aq",
        "--filter",
        f"label=com.docker.compose.project={PROJECT}",
        "--filter",
        "label=com.docker.compose.oneoff=False",
    )
    if result.returncode:
        return {}
    ids = result.stdout.split()
    if not ids:
        return {}
    result = docker(
        "inspect",
        "--format",
        '[{{json (index .Config.Labels "com.docker.compose.service")}},'
        "{{json .Id}},{{json .HostConfig.RestartPolicy.Name}},{{json .State}}]",
        *ids,
    )
    if result.returncode:
        return {}
    containers = {}
    for line in result.stdout.splitlines():
        service, identifier, policy, state = json.loads(line)
        if service in DEPENDENCIES:
            if service in containers:
                raise ValueError("Ambiguous Compose service")
            containers[service] = (identifier, policy, state)
    return containers


def recover_boot_failure(identifier, policy, state):
    # Docker records a start error for failed mounts and runtime setup. A clean
    # manual stop has no start error and stays stopped under unless-stopped.
    if policy not in ("unless-stopped", "always"):
        return False
    if state["Status"] not in ("created", "exited") or not state["Error"]:
        return False
    result = docker("start", identifier)
    if result.returncode:
        log.warning("Docker start failed with exit %d", result.returncode)
    return result.returncode == 0


def endpoints_ready():
    try:
        with urlopen("http://127.0.0.1:8080/login.php", timeout=5) as response:
            if response.status != 200:
                return False
        with socket.create_connection(("127.0.0.1", 7172), timeout=5) as connection:
            return bool(connection.recv(1024))
    except OSError:
        return False


def main():
    log_file = Path(__file__).with_name("startup.log")
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s %(levelname)s %(message)s",
        handlers=[RotatingFileHandler(log_file, maxBytes=256_000, backupCount=2)],
    )
    return wait_until_ready()


def wait_until_ready(timeout=30 * 60):
    log.info("Waiting for Docker Desktop and %s", PROJECT)
    deadline = time.monotonic() + timeout
    previous = None
    states = {}
    while time.monotonic() < deadline:
        try:
            containers = inspect_project()
            ready = set()
            for service, dependencies in DEPENDENCIES.items():
                if service not in containers:
                    continue
                identifier, policy, state = containers[service]
                healthy = state["Health"]["Status"] if "Health" in state else "ready"
                if state["Status"] == "running" and healthy in ("healthy", "ready"):
                    ready.add(service)
                elif all(
                    dependency in ready for dependency in dependencies
                ) and recover_boot_failure(identifier, policy, state):
                    log.info(
                        "Started %s after Docker reported a startup error", service
                    )
            states = {
                service: container[2]["Status"] if service not in ready else "ready"
                for service, container in containers.items()
            }
            if previous != states:
                missing = sorted(DEPENDENCIES.keys() - ready)
                log.info("Waiting for %s", missing or "protocol checks")
                previous = states
            if ready == DEPENDENCIES.keys() and endpoints_ready():
                with urlopen("http://127.0.0.1:8091/", timeout=5) as response:
                    if response.status == 200:
                        log.info(
                            "All %d services ready. Login and game protocol responded.",
                            len(ready),
                        )
                        return 0
        except (OSError, subprocess.TimeoutExpired, ValueError) as error:
            if previous != type(error):
                log.warning("Transient check failed: %s", type(error).__name__)
                previous = type(error)
        time.sleep(5)
    log.error("Startup deadline reached. Last service states: %s", states)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
