"""The fork delta guard must measure against the base FORK_DELTA.md records, and say so when it cannot."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
GUARD = Path("tools/fork_delta_check.sh")
DOC = Path("FORK_DELTA.md")
UPSTREAM_FILE = Path("src/upstream_file.cpp")
ROW = f"- `{UPSTREAM_FILE}`: fork hook.\n"


def find_bash() -> str | None:
    """Prefer the bash that ships with git: a bare lookup can reach another system's bash."""
    try:
        exec_path = subprocess.run(
            ["git", "--exec-path"], check=True, capture_output=True, text=True, timeout=30
        ).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None
    name = "bash.exe" if os.name == "nt" else "bash"
    beside_git = Path(exec_path).resolve().parents[2] / "bin" / name
    if beside_git.is_file():
        return str(beside_git)
    return shutil.which("bash")


BASH = find_bash()
pytestmark = pytest.mark.skipif(BASH is None, reason="bash is required")


def git(repo: Path, *args: str) -> str:
    run = subprocess.run(
        ["git", *args], cwd=repo, check=False, capture_output=True, text=True, timeout=60
    )
    if run.returncode != 0:
        raise AssertionError(f"git {' '.join(args)} in {repo}:\n{run.stderr}")
    return run.stdout.strip()


def commit(repo: Path, message: str) -> None:
    git(repo, "add", "-A")
    git(
        repo,
        "-c",
        "user.name=test",
        "-c",
        "user.email=test@example.com",
        "-c",
        "commit.gpgsign=false",
        "commit",
        "-q",
        "-m",
        message,
    )


def guard(repo: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [BASH, str(GUARD), *args],
        cwd=repo,
        check=False,
        capture_output=True,
        text=True,
        timeout=60,
    )


@pytest.fixture
def fork(tmp_path: Path) -> Path:
    """An upstream line of two commits, and a fork branch that modifies an upstream file after the second."""
    upstream_file = tmp_path / UPSTREAM_FILE
    upstream_file.parent.mkdir(parents=True)
    upstream_file.write_text("int value = 1;\n", encoding="utf-8")
    git(tmp_path, "init", "-q", "-b", "main")
    commit(tmp_path, "upstream before the base")
    upstream_file.write_text("int value = 2;\n", encoding="utf-8")
    commit(tmp_path, "upstream base")
    git(tmp_path, "tag", "base")
    git(tmp_path, "checkout", "-q", "-b", "fork")
    upstream_file.write_text("int value = 2;  // fork hook\n", encoding="utf-8")
    commit(tmp_path, "fork modifies an upstream file")
    (tmp_path / GUARD).parent.mkdir()
    (tmp_path / GUARD).write_bytes((ROOT / GUARD).read_bytes().replace(b"\r\n", b"\n"))
    base = git(tmp_path, "rev-parse", "--short=9", "base")
    (tmp_path / DOC).write_text(f"# delta\n\n- **Upstream base:** `{base}` (test).\n", encoding="utf-8")
    return tmp_path


def test_default_measures_against_the_documented_base(fork: Path):
    result = guard(fork)
    base = git(fork, "rev-parse", "--short=9", "base")
    assert result.returncode == 1
    assert f"== fork_delta_check against {base} ==" in result.stdout
    assert f"  UNDOCUMENTED: {UPSTREAM_FILE} (add a row to FORK_DELTA.md)" in result.stdout


def test_row_for_the_hook_clears_the_guard(fork: Path):
    with (fork / DOC).open("a", encoding="utf-8") as doc:
        doc.write(ROW)
    result = guard(fork)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "  OK: every modified upstream file" in result.stdout


def test_argument_replaces_the_documented_base(fork: Path):
    older = git(fork, "rev-parse", "--short=9", "base~1")
    result = guard(fork, older)
    assert result.returncode == 1
    assert f"== fork_delta_check against {older} ==" in result.stdout
    assert "is not an ancestor of HEAD" not in result.stdout


def test_line_without_the_base_is_refused(fork: Path):
    older = git(fork, "rev-parse", "base~1")
    git(fork, "checkout", "-q", "--detach", older)
    result = guard(fork)
    assert result.returncode == 1
    assert "is not an ancestor of HEAD" in result.stdout
    assert "UNDOCUMENTED" not in result.stdout


@pytest.mark.parametrize(
    "base_line,reason",
    [
        ("", "has no '**Upstream base:** `<sha>`' line"),
        ("`0000000000`", "unknown ref '0000000000'"),
    ],
)
def test_unusable_base_is_an_error_not_a_verdict(fork: Path, base_line: str, reason: str):
    (fork / DOC).write_text(f"# delta\n\n- **Upstream base:** {base_line} (test).\n", encoding="utf-8")
    result = guard(fork)
    assert result.returncode == 2
    assert reason in result.stderr
    assert "fork_delta_check against" not in result.stdout
