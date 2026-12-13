"""Publish the native census and confirmed progress for the read-only WSL monitor."""

import argparse
import json
import os
import re
import subprocess
import sys
import time
from datetime import UTC, datetime
from pathlib import Path, PurePosixPath

# Installed next to this script in WSL, or available in the Brain source checkout.
if not Path(__file__).with_name("population_census.py").is_file():
    sys.path.insert(
        0, str(Path(__file__).resolve().parents[1] / "brain/src/canary_brain")
    )
from population_census import choose_census

PROJECT = "canary-bots-wsl"
BRAIN_ROOT = PurePosixPath("/var/lib/canary-brain")


def container_call(*args: str) -> str:
    try:
        result = subprocess.run(
            ["docker", *args],
            capture_output=True,
            text=True,
            errors="replace",
            check=False,
            timeout=7,
        )
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return result.stdout + result.stderr if result.returncode == 0 else ""


def native_census(previous: str = "", *, logs: str | None = None) -> str:
    if logs is None:
        logs = container_call(
            "logs", "--timestamps", "--tail", "350", f"{PROJECT}-game-1"
        )
    samples = []
    # A busy game can rotate a still-current native sample out of the bounded tail.
    for line in [previous, *logs.splitlines()]:
        if "[BotPopulation]" not in line and "[BotHibernation]" not in line:
            continue
        stamp, _, message = line.partition(" ")
        if not stamp.endswith("Z"):
            continue
        try:
            at = datetime.fromisoformat(stamp).timestamp()
        except (ValueError, OverflowError, OSError):
            continue
        samples.append((at, message))
    latest = choose_census(samples, time.time())
    if latest is None:
        return ""
    at, _, message = latest
    stamp = datetime.fromtimestamp(at, UTC).isoformat().replace("+00:00", "Z")
    return f"{stamp} {message}\n"


def publish_json(directory: Path, name: str, data: dict) -> None:
    temporary = directory / f".{name}.{os.getpid()}.tmp"
    temporary.write_text(json.dumps(data) + "\n", encoding="utf-8")
    temporary.chmod(0o644)
    temporary.replace(directory / name)


_PROGRESS = re.compile(
    r"(?:\[[0-9:. -]+\] \[info\] )?"
    r"\[ProgressSave\] guid=65001 level=[1-9][0-9]{0,9} xp=([0-9]{1,20})"
)


def publish_progress(directory: Path, logs: str, started_at: float) -> None:
    """Keep the newest full save only while successive log windows overlap."""
    target = directory / "progress-65001.json"
    now = time.time()
    first = now
    last = 0.0
    saved = 0.0
    xp = 0
    for line in logs.splitlines():
        stamp, _, message = line.partition(" ")
        if not stamp.endswith("Z"):
            continue
        try:
            at = datetime.fromisoformat(stamp).timestamp()
        except (OSError, ValueError, OverflowError):
            continue
        if not 0 < started_at <= at <= now:
            continue
        first, last = min(first, at), max(last, at)
        if at >= saved and (match := _PROGRESS.fullmatch(message.rstrip())):
            saved, xp = at, int(match[1])
    if last and not saved and not target.is_symlink():
        try:
            with target.open("rb") as source:
                prior = json.loads(source.read(512))
            if (
                prior["started_at"] == started_at
                and first <= prior["through"] <= last
                and started_at <= prior["saved_at"] <= prior["through"]
                and type(prior["xp"]) is int
            ):
                saved, xp = prior["saved_at"], prior["xp"]
        except (OSError, ValueError, TypeError, KeyError):
            pass
    if not saved or now - last > 45:
        target.unlink(missing_ok=True)
        return
    publish_json(
        directory,
        target.name,
        {"started_at": started_at, "through": last, "saved_at": saved, "xp": xp},
    )


def volume_file(value: object) -> str | None:
    if not isinstance(value, str) or not value or "\0" in value:
        return None
    path = PurePosixPath(value)
    if not path.is_relative_to(BRAIN_ROOT) or ".." in path.parts or path == BRAIN_ROOT:
        return None
    return str(path.relative_to(BRAIN_ROOT))


def publish_sources(directory: Path) -> dict:
    """Only volume-relative database names cross into the snapshot container."""
    target = directory / "snapshot-sources.json"
    try:
        worker = json.loads(
            (directory.parent / "config/worker.json").read_text(encoding="utf-8")
        )
        if not isinstance(worker, dict):
            raise TypeError("invalid worker configuration")
        state = volume_file(worker.get("state_file"))
        budget = worker.get("budget_file")
        publish_json(
            directory,
            target.name,
            {
                "version": 1,
                "state_file": state,
                "budget_file": state if budget is None else volume_file(budget),
            },
        )
        return worker
    except (OSError, TypeError, ValueError):
        # Never leave an older integrated-ledger configuration active.
        target.unlink(missing_ok=True)
        raise


def publish_settings(directory: Path) -> None:
    settings = directory.parent / "config"
    worker = publish_sources(directory)
    game = json.loads((settings / "server.json").read_text(encoding="utf-8"))
    fields = (
        "mode",
        "provider",
        "monthly_usd",
        "awake_autonomy",
        "max_awake_bots",
        "awake_model_interval_seconds",
    )
    public = {field: worker[field] for field in fields if field in worker}
    if isinstance(gateway := worker.get("gateway"), dict):
        public["gateway"] = {
            field: gateway[field]
            for field in ("provider", "effective_model", "decision_api")
            if field in gateway
        }
    for name, data in (
        ("worker", public),
        ("server", {"awake_autonomy_percent": game.get("awake_autonomy_percent")}),
    ):
        publish_json(directory, f"{name}-public.json", data)


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Censo nativo para o Observatório Canary"
    )
    parser.add_argument("--directory", type=Path, required=True)
    parser.add_argument(
        "--prepare",
        action="store_true",
        help="Publicar apenas as configurações do painel",
    )
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    if args.prepare:
        publish_settings(args.directory)
        return
    import fcntl

    with (args.directory / "population.lock").open("a", encoding="utf-8") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return
        output = args.directory / "population.log"
        temporary = args.directory / ".population.tmp"
        previous = ""
        if output.is_file():
            with output.open(encoding="utf-8", errors="replace") as prior:
                previous = prior.readline(512)
        while True:
            try:
                publish_sources(args.directory)
            except (OSError, TypeError, ValueError):
                print("Fontes de gastos indisponíveis.", flush=True)
            running = container_call(
                "inspect", "--format", "{{.State.Running}}", f"{PROJECT}-monitor-1"
            ).strip()
            if running == "true":
                game = f"{PROJECT}-game-1"
                logs = container_call("logs", "--timestamps", "--tail", "350", game)
                previous = native_census(previous, logs=logs)
                started = container_call(
                    "inspect",
                    "--format",
                    "{{if .State.Running}}{{.State.StartedAt}}{{end}}",
                    game,
                ).strip()
                try:
                    started_at = datetime.fromisoformat(started).timestamp()
                except (OSError, ValueError, OverflowError):
                    started_at = 0.0
                try:
                    publish_progress(args.directory, logs, started_at)
                except OSError:
                    # The dashboard ages out the receipt. Keep publishing the census.
                    print("Registro de progresso indisponível.", flush=True)
                temporary.write_text(previous, encoding="utf-8")
                temporary.chmod(0o644)
                temporary.replace(output)
            time.sleep(15)


if __name__ == "__main__":
    main()
