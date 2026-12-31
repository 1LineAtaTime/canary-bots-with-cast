"""Write guard for the bot data tools that write to a game database.

import_to_mysql.py and generate.py (bot_population_generator) import this module from their own
folder. A tool that WRITES calls require_test_db() (or why_refused()) before its first write and
refuses anything that is not a disposable database on the allowlist below, so a mistyped or
defaulted name never overwrites the live server's database. There is no override flag on purpose:
to use another scratch database, add its name to TEST_DBS here.

  python dbguard.py check <db_name>     exit 0 if writable, 3 (with the reason) if refused
  python dbguard.py list                the allowlist, one name per line
"""
from __future__ import annotations

import sys

# Disposable / test databases the tools may write to.
TEST_DBS = frozenset({
    "canary_scratch",     # import_to_mysql.py --create scratch copy (the name its docs use)
    "canary_test",
})


def allow_local() -> None:
    """Kept for compatibility with the development tools; the public allowlist has no local extras."""


def normalize(name) -> str:
    return str(name or "").strip().strip("`\"'").strip().lower()


def why_refused(name) -> str | None:
    """None if `name` is an allowlisted test DB, else a one-line reason."""
    n = normalize(name)
    if not n:
        return "no database name (an empty name would fall back to the client default)"
    if n not in TEST_DBS:
        return f"'{n}' is not an allowlisted test database"
    return None


class ProductionDbRefused(SystemExit):
    """Raised instead of writing (a SystemExit, so a CLI tool exits with the message)."""

    def __init__(self, msg: str):
        super().__init__(msg)
        self.msg = msg

    def __str__(self) -> str:
        return self.msg


def require_test_db(name, tool: str, what: str = "write to") -> str:
    """Return the normalized name, or raise ProductionDbRefused with a clear message."""
    why = why_refused(name)
    if why:
        raise ProductionDbRefused(
            f"REFUSED: {tool} will not {what} database {normalize(name) or '<none>'!r}: {why}. "
            f"Allowed test DBs: {', '.join(sorted(TEST_DBS))} (add a name to TEST_DBS in dbguard.py).")
    return normalize(name)


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "check":
        why = why_refused(argv[1])
        if why:
            print(f"REFUSED: {why}. Allowed: {', '.join(sorted(TEST_DBS))}", file=sys.stderr)
            return 3
        return 0
    if argv[:1] == ["list"]:
        print("\n".join(sorted(TEST_DBS)))
        return 0
    print("usage: dbguard.py check <db_name> | list", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
