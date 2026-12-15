"""Exercise the WSL installer and legacy task and danger migrations in a private MariaDB 11.4."""

import hashlib
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.qa.integration import IMAGE
from deployment.wsl.danger_recovery import TTL, render


def prepare(workspace):
    deployment = workspace / "deployment/wsl"
    deployment.mkdir(parents=True)
    shutil.copy(ROOT / "schema.sql", workspace)
    shutil.copytree(ROOT / "database/bots", workspace / "database/bots")
    for name in ("setup.py", "rsa_key.py", "runtime-schema.sql"):
        shutil.copy(ROOT / "deployment/wsl" / name, deployment)
    setup = [sys.executable, str(deployment / "setup.py")]
    subprocess.run(setup, check=True)
    initdb = deployment / "initdb"
    private_key = deployment / "runtime/secrets/canary-rsa-key.pem"
    public_key = deployment / "runtime/config/canary-rsa-public.pem"
    private_digest = hashlib.sha256(private_key.read_bytes()).digest()
    assert private_key.stat().st_mode & 0o077 == 0
    assert public_key.is_file()
    generated = {p.name: hashlib.sha256(p.read_bytes()).digest() for p in initdb.glob("*.sql")}
    settings = {
        ".env": b"BOT_PLAYERS_ONLINE=37\n",
        "runtime/config/server.json": b'{"mode":"shadow"}\n',
        "runtime/config/worker.json": b'{"provider":"fake"}\n',
    }
    for name, contents in settings.items():
        (deployment / name).write_bytes(contents)
    subprocess.run(setup, check=True)
    assert hashlib.sha256(private_key.read_bytes()).digest() == private_digest
    assert public_key.is_file()
    for name, contents in settings.items():
        assert (deployment / name).read_bytes() == contents, name
    assert {p.name: hashlib.sha256(p.read_bytes()).digest() for p in initdb.glob("*.sql")} == generated
    return initdb


def verify_database(container):
    def sql(statement):
        return subprocess.check_output(
            ["docker", "exec", "-i", container, "sh", "-c",
             'exec mariadb --user=root --password="$MARIADB_ROOT_PASSWORD" -BN canary'],
            input=statement, text=True,
        ).strip()

    version = sql("SELECT VERSION()")
    assert version.startswith("11.4."), version
    assert sql("SELECT COUNT(*) FROM players WHERE account_id=65000") == "997"
    assert sql("""SELECT AUTO_INCREMENT FROM information_schema.TABLES
                  WHERE TABLE_SCHEMA=DATABASE() AND TABLE_NAME IN ('accounts','players')
                  ORDER BY TABLE_NAME""").splitlines() == ["65001", "66100"]
    column = """SELECT DATA_TYPE, IS_NULLABLE, LOWER(COLUMN_DEFAULT)
                FROM information_schema.COLUMNS WHERE TABLE_SCHEMA=DATABASE()
                AND TABLE_NAME='bot_state_persistence' AND COLUMN_NAME='saved_at'"""
    assert sql(column) == "timestamp\tNO\tcurrent_timestamp()"
    assert sql("""SELECT TABLE_COLLATION LIKE 'utf8mb4%' FROM information_schema.TABLES
                  WHERE TABLE_SCHEMA=DATABASE() AND TABLE_NAME='bot_state_persistence'""") == "1"
    sql("""INSERT INTO bot_state_persistence(guid,name,hunt_script_id) VALUES (65001,'Fixture',17)""")
    assert sql("""SELECT ai_state, saved_at BETWEEN NOW() - INTERVAL 1 MINUTE AND NOW()
                  FROM bot_state_persistence WHERE guid=65001""") == "1\t1"
    print(f"PASS: WSL setup repeated, {version}, 997 bots, ID reservations and fresh task schema")

    # The old WSL schema differed by just this column. Keep its populated row.
    sql("ALTER TABLE bot_state_persistence DROP COLUMN saved_at")
    repair = (ROOT / "database/bots/24_bot_state_persistence_saved_at.sql").read_text()
    sql(repair)
    assert sql(column) == "timestamp\tNO\tcurrent_timestamp()"
    assert sql("""SELECT name, ai_state, hunt_script_id,
                         saved_at BETWEEN NOW() - INTERVAL 1 MINUTE AND NOW()
                  FROM bot_state_persistence WHERE guid=65001""") == "Fixture\t1\t17\t1"
    sql("""UPDATE bot_state_persistence SET saved_at=NOW() - INTERVAL 25 HOUR WHERE guid=65001;
           INSERT INTO bot_state_persistence(guid,name) VALUES (65002,'Fresh');""")
    before = sql("SELECT guid,saved_at FROM bot_state_persistence ORDER BY guid")
    sql(repair)
    assert sql("SELECT guid,saved_at FROM bot_state_persistence ORDER BY guid") == before
    fresh = "saved_at >= NOW() - INTERVAL 24 HOUR"
    sql("""UPDATE bot_state_persistence SET saved_at=NOW() - INTERVAL 25 HOUR WHERE guid=65002;
           INSERT INTO bot_state_persistence(guid,name,ai_state) VALUES (65002,'Fresh',2)
           ON DUPLICATE KEY UPDATE ai_state=VALUES(ai_state),saved_at=CURRENT_TIMESTAMP""")
    assert sql(f"SELECT guid FROM bot_state_persistence WHERE {fresh}") == "65002"
    sql(f"DELETE FROM bot_state_persistence WHERE NOT ({fresh})")
    assert sql("SELECT guid,ai_state FROM bot_state_persistence") == "65002\t2"
    print("PASS: legacy state preserved, migration 24 repeatable, upsert refreshes age, 25-hour state expires")

    # Fresh and upgraded databases must expose identical keys, types and indexes.
    ddl = sql("SHOW CREATE TABLE bot_hunt_danger")
    sql("DROP TABLE bot_hunt_danger")
    migrate = (ROOT / "database/bots/25_bot_hunt_danger.sql").read_text()
    sql(migrate)
    assert sql("SHOW CREATE TABLE bot_hunt_danger") == ddl
    now = int(sql("SELECT UNIX_TIMESTAMP()"))
    row = dict(script_id=13, pos_x=55, pos_y=60, pos_z=3, radius=14, min_party=3,
               score=45, deaths=1, near_deaths=0, last_seen=now - 180)
    restore = render({"latest": [
        row, dict(row, pos_z=5), dict(row, pos_z=6, last_seen=now - TTL),
        dict(row, pos_z=7, last_seen=now + 600),
    ]})
    assert sql(restore) == "2"
    zones = "SELECT pos_z, score, last_seen, expires_at FROM bot_hunt_danger ORDER BY pos_z"
    assert sql(zones).splitlines() == [f"{z}\t45\t{now-180}\t{now-180+TTL}" for z in (3, 5)]
    sql(f"UPDATE bot_hunt_danger SET score=90, deaths=2, last_seen={now}, expires_at={now+TTL} WHERE pos_z=3")
    before = sql(zones)
    sql(migrate)
    assert sql(restore) == "0"
    assert sql(render({"latest": [dict(row, pos_x=56)]})) == "0"
    assert sql(zones) == before
    print("PASS: migration 25 matches fresh install, replay preserves TTL, centres and later events")


def main():
    with tempfile.TemporaryDirectory(prefix="canary-wsl-bootstrap-") as directory:
        initdb = prepare(Path(directory))
        name = "canary-wsl-bootstrap-qa-" + uuid.uuid4().hex[:12]
        container = subprocess.check_output(
            ["docker", "run", "--detach", "--rm", "--pull=missing", "--name", name, "--network", "none",
             "--label", "com.docker.compose.project=canary-bots-wsl",
             "--label", "com.docker.compose.oneoff=True",
             "--label", "com.docker.compose.service=quality-bootstrap",
             "--tmpfs", "/var/lib/mysql",
             "--mount", f"type=bind,src={initdb},dst=/docker-entrypoint-initdb.d,readonly",
             "-e", "MARIADB_DATABASE=canary", "-e", "MARIADB_ROOT_PASSWORD=bootstrap-qa-only", IMAGE],
            text=True,
        ).strip()
        try:
            # The temporary server also answers SQL while the entrypoint imports.
            for _ in range(180):
                state = subprocess.check_output(
                    ["docker", "inspect", "-f", "{{.State.Status}}", container], text=True,
                ).strip()
                if state != "running":
                    raise RuntimeError(f"MariaDB initialization ended with state {state}")
                process = subprocess.run(
                    ["docker", "exec", container, "cat", "/proc/1/comm"], capture_output=True, text=True,
                )
                if process.stdout.strip() == "mariadbd" and subprocess.run(
                    ["docker", "exec", container, "healthcheck.sh", "--connect", "--innodb_initialized"],
                    capture_output=True,
                ).returncode == 0:
                    break
                time.sleep(1)
            else:
                raise TimeoutError("MariaDB did not finish the WSL bootstrap")
            verify_database(container)
            subprocess.run(
                [sys.executable, str(ROOT / "tests/bot_installation_test.py"), "--container", container],
                check=True,
            )
        except Exception:
            subprocess.run(["docker", "logs", "--timestamps", "--tail", "30", container])
            raise
        finally:
            subprocess.run(
                ["docker", "rm", "--force", container], check=True, stdout=subprocess.DEVNULL,
            )
            remaining = subprocess.check_output(
                ["docker", "ps", "-aq", "--filter", f"id={container}"], text=True,
            )
            assert not remaining.strip(), f"QA container remains: {name}"
            print(f"Removed disposable MariaDB container {name}")


if __name__ == "__main__":
    main()
