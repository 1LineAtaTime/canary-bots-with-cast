"""Render local configuration without logging credentials, then run Canary."""
import ctypes
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path


def port(environ, name, default):
    value = environ.get(name, str(default))
    if not value.isdecimal() or not 1 <= int(value) <= 65535:
        raise ValueError(f"{name} must be a TCP port between 1 and 65535")
    return int(value)


def render(environ, config):
    """config.lua.dist plus the deployment overrides; unset QA flags leave the operational output unchanged."""
    login_port = port(environ, "GAME_LOGIN_PORT", 7171)
    game_port = port(environ, "GAME_PROTOCOL_PORT", 7172)
    status_port = port(environ, "GAME_STATUS_PORT", 7173)
    if len({login_port, game_port, status_port}) != 3:
        raise ValueError("game protocol ports must be distinct")

    values = {
        "mysqlHost": "database", "mysqlUser": "canary",
        "mysqlPass": environ["MARIADB_PASSWORD"], "mysqlDatabase": "canary",
        "ip": environ.get("GAME_PUBLIC_IP", "127.0.0.1"),
        "serverName": "Canary bots with cast - WSL",
        "dataPackDirectory": "data-otservbr-global",
    }
    config += "\n-- Local WSL deployment overrides\n"
    config += "\n".join(f"{name} = {json.dumps(value)}" for name, value in values.items())
    config += f"\nmysqlPort = 3306\nloginProtocolPort = {login_port}\ngameProtocolPort = {game_port}\nstatusProtocolPort = {status_port}\n"
    if environ.get("GAME_DISABLE_MAP_DOWNLOAD") == "1":
        config += "toggleDownloadMap = false\n"
    # QA only: the daily global save keeps saving and resetting, but no longer shuts the server down.
    shutdown = environ.get("GAME_DISABLE_GLOBAL_SAVE_SHUTDOWN", "")
    if shutdown not in ("", "1"):
        raise ValueError("GAME_DISABLE_GLOBAL_SAVE_SHUTDOWN must be 1 or unset")
    if shutdown == "1":
        config += "globalServerSaveShutdown = false\n"
    references = environ.get("BOT_POPULATION_REFERENCE_BOTS", "")
    if references:
        positive_integer = r"[1-9][0-9]*"
        player_mode = rf"players(?::{positive_integer})?(?:@{positive_integer}(?:\+{positive_integer})*)?"
        if not re.fullmatch(rf"(?:{player_mode}|[0-9]+)(?:,[0-9]+)*", references):
            raise ValueError("BOT_POPULATION_REFERENCE_BOTS must contain bot GUIDs or players[:gap][@GUID+GUID] followed by optional bot GUIDs")
        config += f"botPopulationReferenceBots = {json.dumps(references)}\n"
    config += f"botPlayersOnline = {int(environ.get('BOT_PLAYERS_ONLINE', '997'))}\n"
    config += "enableMetrics = false\n"
    config += 'houseLoseAfterInactivity = 0\nhouseRentPeriod = "never"\n'
    return config


def database_ready():
    """One authenticated read using the same libmariadb3 already in the game image."""
    lib = ctypes.CDLL("libmariadb.so.3")
    handle, string = ctypes.c_void_p, ctypes.c_char_p
    lib.mysql_init.argtypes = [handle]
    lib.mysql_init.restype = handle
    lib.mysql_real_connect.argtypes = [
        handle,
        string,
        string,
        string,
        string,
        ctypes.c_uint,
        string,
        ctypes.c_ulong,
    ]
    lib.mysql_real_connect.restype = handle
    lib.mysql_query.argtypes = [handle, string]
    lib.mysql_query.restype = ctypes.c_int
    lib.mysql_store_result.argtypes = [handle]
    lib.mysql_store_result.restype = handle
    lib.mysql_free_result.argtypes = [handle]
    lib.mysql_free_result.restype = None
    lib.mysql_close.argtypes = [handle]
    lib.mysql_close.restype = None

    connection = lib.mysql_init(None)
    if not connection:
        return False
    try:
        if not lib.mysql_real_connect(
            connection,
            b"database",
            b"canary",
            os.environ["MARIADB_PASSWORD"].encode(),
            b"canary",
            3306,
            None,
            0,
        ):
            return False
        if lib.mysql_query(connection, b"SELECT 1"):
            return False
        result = lib.mysql_store_result(connection)
        if not result:
            return False
        lib.mysql_free_result(result)
        return True
    finally:
        lib.mysql_close(connection)


def wait_for_database(timeout=120):
    """Docker can restart game before the database healthcheck has passed."""
    deadline = time.monotonic() + timeout
    attempts = 0
    while (remaining := deadline - time.monotonic()) > 0:
        attempts += 1
        try:
            # Bound DNS, handshake and query as one operation. The password stays
            # in the inherited environment, never in argv or driver diagnostics.
            probe = subprocess.run(
                [sys.executable, "-IB", __file__, "--check-database"],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=min(3, remaining),
                check=False,
            )
            if probe.returncode == 0 and time.monotonic() < deadline:
                print(f"[DatabaseReady] ready attempts={attempts}", flush=True)
                return
        except subprocess.TimeoutExpired:
            pass
        if attempts == 1:
            print("[DatabaseReady] waiting", flush=True)
        time.sleep(max(0, min(1, deadline - time.monotonic())))
    raise SystemExit(f"[DatabaseReady] timeout attempts={attempts}")


def main():
    Path("config.lua").write_text(
        render(os.environ, Path("config.lua.dist").read_text())
    )
    if Path("/etc/canary-brain/server.json").is_file():
        shutil.copyfile("/etc/canary-brain/server.json", "data/bot/brain.json")
    wait_for_database()
    if os.environ.get("CANARY_SHUTDOWN_LOCK") == "1":
        # The inherited directory descriptor closes even on a process crash.
        import fcntl

        lock = os.open("/run/canary-shutdown", os.O_RDONLY | os.O_DIRECTORY)
        fcntl.flock(lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
        os.set_inheritable(lock, True)
    os.execv("/canary/canary", ["/canary/canary"])


if __name__ == "__main__":
    if sys.argv[1:] == ["--check-database"]:
        sys.exit(0 if database_ready() else 1)
    main()
