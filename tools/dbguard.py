"""Write guard for repo tools that touch a game database (#266).

`canary` on the production DB server is the LIVE 15.00 database. `.claude/secrets.local` names it
in DB_NAME because other tools read it (read-only) from there, so any tool that falls back to that
value -- or to a hard-coded "canary" -- writes into production. That happened: a tools/bottest
runner started without `--profile` queued bot_commands rows into canary.

Every repo tool that WRITES (bot_commands, bot_* tables, bot players) calls require_test_db()
before its first write and refuses anything that is not on the allowlist below. There is no
override flag and no environment escape on purpose: adding a new disposable database means adding
its name here, in a reviewed commit.

  python tools/dbguard.py check <db_name>     exit 0 if writable, 3 (with the reason) if refused
  python tools/dbguard.py list                the allowlist, one name per line
"""
from __future__ import annotations

import sys

# Disposable / test databases the repo tools may write to. Keep in sync with the harness.json
# profiles (tools/bottest) and the bash copy in tools/bot_population_generator/apply_monk_conversion.sh (+ apply_level_redistribution.sh)
# (tools/bottest/test_dbguard.py fails if they drift).
TEST_DBS = frozenset({
    "canary_1525_port",   # the 15.25 port: LXC `canary` unit (port1525.conf drop-in), WSL wsl-port
    "canary_1525_ctl",    # P5 control arm (WSL)
    "canary_1525_up",     # P5 stock-upstream arm (WSL)
    "canary_1525_win",    # P5 V13 Windows canary.exe (WSL MySQL)
    "canary_1525_cast",   # #163 allowPlayerCast arm (WSL)
    "canary_scratch",     # tools/bot_csv/import_to_mysql.py --create scratch copy
    "canary_test",        # CI / local MariaDB rig
    "canary_smoke",       # .github/scripts/smoke_test_canary.py
})

# Named explicitly so the refusal can say WHY. Anything off the allowlist is refused anyway.
PRODUCTION_DBS = frozenset({"canary"})


class ProductionDbRefused(SystemExit):
    """Raised instead of writing. A SystemExit subclass so a CLI tool that does not catch it exits
    with the message (no traceback); the harness catches it and reports INFRA."""

    def __init__(self, msg: str):
        super().__init__(msg)
        self.msg = msg

    def __str__(self) -> str:
        return self.msg


def normalize(name) -> str:
    return str(name or "").strip().strip("`\"'").strip().lower()


def why_refused(name) -> str | None:
    """None if `name` is an allowlisted test DB, else a one-line reason."""
    n = normalize(name)
    if not n:
        return "no database name (an empty name would fall back to the client default)"
    if n in PRODUCTION_DBS:
        return f"'{n}' is the LIVE 15.00 production database"
    if n not in TEST_DBS:
        return f"'{n}' is not an allowlisted test database"
    return None


def require_test_db(name, tool: str, what: str = "write to") -> str:
    """Return the normalized name, or raise ProductionDbRefused with a clear message."""
    why = why_refused(name)
    if why:
        raise ProductionDbRefused(
            f"REFUSED (#266): {tool} will not {what} database {normalize(name) or '<none>'!r}: {why}. "
            f"Allowed test DBs: {', '.join(sorted(TEST_DBS))}. "
            "Pick one explicitly (harness: --profile, e.g. lxc-port-dropin; botperf/botctl: --db or "
            "BOTPERF_DB). New test DBs are added to TEST_DBS in tools/dbguard.py.")
    return normalize(name)


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "check":
        why = why_refused(argv[1])
        if why:
            print(f"REFUSED (#266): {why}. Allowed: {', '.join(sorted(TEST_DBS))}", file=sys.stderr)
            return 3
        return 0
    if argv[:1] == ["list"]:
        print("\n".join(sorted(TEST_DBS)))
        return 0
    print("usage: dbguard.py check <db_name> | list", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
