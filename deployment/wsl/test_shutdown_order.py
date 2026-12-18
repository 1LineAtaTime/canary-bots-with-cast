"""Exercise the two production entry points using an isolated directory and stub server."""

import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

import pytest


@pytest.mark.skipif(
    sys.platform != "linux" or not shutil.which("flock"), reason="Linux flock"
)
def test_database_waits_across_timeout_and_duplicate_term(tmp_path):
    root = Path(__file__).parent
    # Run the actual exec path with a harmless sleeping process as the game.
    game = (
        (root / "game-entrypoint.py")
        .read_text()
        .replace('"/run/canary-shutdown"', "os.getcwd()")
        .replace('"/canary/canary"', '"./game"')
    )
    (tmp_path / "entry.py").write_text(game)
    (tmp_path / "config.lua.dist").write_text("-- test")
    (tmp_path / "game").write_text("#!/bin/bash\ntouch game-ready\nexec sleep 20\n")
    (tmp_path / "game").chmod(0o700)
    child = tmp_path / "docker-entrypoint.sh"
    child.write_text(
        "#!/bin/bash\ntrap 'touch stopped; exit 0' TERM\ntouch db-ready\nwhile :; do sleep 0.05; done\n"
    )
    child.chmod(0o700)
    wrapper = (
        (root / "database-shutdown.sh")
        .read_text()
        .replace("/run/canary-shutdown", ".")
        .replace("flock -x -w 10", "flock -x -w 0.1")
    )
    env = dict(
        os.environ, PATH=f"{tmp_path}:{os.environ['PATH']}", CANARY_SHUTDOWN_LOCK="1"
    )

    def wait_for_file(name):
        for _ in range(200):
            if (tmp_path / name).exists():
                return
            time.sleep(0.02)
        pytest.fail(f"{name} did not appear")

    processes = []

    def spawn(cmd, **kwargs):
        process = subprocess.Popen(
            cmd, cwd=tmp_path, env=env, start_new_session=True, **kwargs
        )
        processes.append(process)
        return process

    try:
        player = spawn(
            [
                sys.executable,
                "-B",
                "-c",
                "import entry; entry.render=lambda *_: ''; entry.wait_for_database=lambda: None; entry.main()",
            ]
        )
        wait_for_file("game-ready")
        with (tmp_path / "events").open("w") as log:
            database = spawn(["bash", "-c", wrapper], stderr=log)
            wait_for_file("db-ready")
            database.terminate()
            for _ in range(150):
                if "waiting for game release" in (tmp_path / "events").read_text():
                    break
                time.sleep(0.02)
            else:
                pytest.fail(
                    "the lock did not survive exec or the database stopped early"
                )
            database.terminate()
            assert database.poll() is None and not (tmp_path / "stopped").exists()
            player.terminate()
            player.wait(timeout=3)
            assert database.wait(timeout=4) == 0
            assert (tmp_path / "stopped").exists()
    finally:
        for child_process in processes:
            if child_process.poll() is None:
                os.killpg(child_process.pid, signal.SIGKILL)
                child_process.wait(timeout=3)
