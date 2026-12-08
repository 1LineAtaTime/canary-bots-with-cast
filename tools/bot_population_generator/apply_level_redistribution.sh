#!/usr/bin/env bash
# ============================================================================
# apply_level_redistribution.sh — #476: max bot level 1200 -> 1800, more bots at 900-1699, IN PLACE.
#
#   DB_HOST=.. DB_PORT=.. DB_USER=.. DB_PASS=.. DB_NAME=canary_1525_port \
#     ./apply_level_redistribution.sh apply             # the real thing (canary STOPPED)
#   ... ./apply_level_redistribution.sh dryrun [SCRATCH_DB]  # copy of the bot rows into SCRATCH_DB
#                                                          # (default <DB_NAME>_lvldry), migrate,
#                                                          # verify, roll back, verify, drop it
#   ... ./apply_level_redistribution.sh rollback BEFORE_SQL  # put a .before.sql back (STOPPED)
#
# The migration is database/bots/28_bot_level_redistribution_1800.sql (generate.py --emit-update):
# per bot id it rewrites level, vocation (promotion only, the base is kept), health(max),
# mana(max), experience and cap. Names, looks, towns, skills and storage are untouched.
# Ship the .so with the equipment.csv 900/1300 rows + the equipBot clamp (same PR) FIRST, or a
# level-1300+ bot is dressed from its level-900 row (harmless, just less varied).
#
# players-row edits need canary STOPPED: every save rewrites the full row from memory, so a running
# server silently reverts this (memory: project_bot_rename_997). Same mechanics as
# apply_monk_conversion.sh (#197), whose guard/players_online notes apply here verbatim.
#
# Writes into OUT_DIR (default ./level_redistribution_<ts>/): the mysqldump of every bot row, the
# .before.sql regenerated from the LIVE rows (exact rollback), and the verification output.
# ============================================================================
set -euo pipefail

MODE="${1:-}"
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SQL="$DIR/../../database/bots/28_bot_level_redistribution_1800.sql"
DB_HOST="${DB_HOST:-127.0.0.1}"; DB_PORT="${DB_PORT:-3306}"; DB_USER="${DB_USER:-root}"
DB_PASS="${DB_PASS:-}"; DB_NAME="${DB_NAME:-canary_1525_port}"
# #266: apply/rollback write DB_NAME, so it must be a test DB. Keep this list identical to TEST_DBS
# in tools/dbguard.py (tools/bottest/test_dbguard.py fails if they drift). The live 15.00 `canary`
# is never on it.
TEST_DBS="canary_1525_cast canary_1525_ctl canary_1525_port canary_1525_up canary_1525_win canary_scratch canary_smoke canary_test"
require_test_db() {
	case " $TEST_DBS " in
	*" $1 "*) ;;
	*) echo "REFUSED (#266): will not write database '$1' (not an allowlisted test DB; allowed: $TEST_DBS)" >&2; exit 9;;
	esac
}
case "$MODE" in
apply|rollback) require_test_db "$DB_NAME";;   # before anything is read, dumped or written
esac
ACC=65000
EXPECT=997
TS="$(date +%Y%m%d_%H%M%S)"
OUT_DIR="${OUT_DIR:-./level_redistribution_${TS}}"
mkdir -p "$OUT_DIR"

my() { mysql -h "$DB_HOST" -P "$DB_PORT" -u "$DB_USER" ${DB_PASS:+-p"$DB_PASS"} "$@" 2> >(grep -v "Using a password" >&2); }
dump() { mysqldump -h "$DB_HOST" -P "$DB_PORT" -u "$DB_USER" ${DB_PASS:+-p"$DB_PASS"} "$@" 2> >(grep -v "Using a password" >&2); }

COLS="id,level,vocation,health,healthmax,mana,manamax,experience,cap,name,looktype,town_id,maglevel,skill_sword"

# .before.sql from the LIVE rows of db $1 (exact rollback, whatever changed since the snapshot)
make_before() {
	local db="$1" out="$2"
	{
		echo "-- #476 level redistribution rollback, generated $(date -Is) from $db (live rows)"
		echo "START TRANSACTION;"
		my -N -B "$db" -e "SELECT CONCAT('UPDATE \`players\` SET \`level\`=',level,', \`vocation\`=',vocation,', \`health\`=',health,', \`healthmax\`=',healthmax,', \`mana\`=',mana,', \`manamax\`=',manamax,', \`experience\`=',experience,', \`cap\`=',cap,' WHERE \`id\`=',id,' AND \`account_id\`=$ACC;') FROM players WHERE account_id=$ACC ORDER BY id"
		echo "COMMIT;"
	} > "$out"
	local n; n="$(grep -c '^UPDATE' "$out")"
	[ "$n" -eq "$EXPECT" ] || { echo "before.sql has $n rows, expected $EXPECT"; exit 3; }
}

# See apply_monk_conversion.sh: players_online keeps bot rows after a stop; with canary verifiably
# stopped, CANARY_STOPPED_VERIFIED=1 clears them (the next boot re-inserts the online set).
guard_stopped() {
	local online
	online="$(my -N -B "$DB_NAME" -e "SELECT COUNT(*) FROM players_online po JOIN players p ON p.id=po.player_id WHERE p.account_id=$ACC")"
	if [ "$online" -ne 0 ] && [ "${CANARY_STOPPED_VERIFIED:-0}" = 1 ]; then
		my "$DB_NAME" -e "DELETE po FROM players_online po JOIN players p ON p.id=po.player_id WHERE p.account_id=$ACC"
		echo "cleared $online stale bot rows from players_online (CANARY_STOPPED_VERIFIED=1)"
		online=0
	fi
	[ "$online" -eq 0 ] || { echo "REFUSING: $online bots in players_online — stop canary first (bot rows outlive a stop: verify it is stopped, then CANARY_STOPPED_VERIFIED=1)"; exit 4; }
}

guard_roster() {
	local n; n="$(my -N -B "$1" -e "SELECT COUNT(*) FROM players WHERE account_id=$ACC")"
	[ "$n" -eq "$EXPECT" ] || { echo "REFUSING: $n bot rows in $1, the migration was generated for $EXPECT"; exit 2; }
}

verify() {
	my -t "$1" -e "SELECT CASE WHEN level<100 THEN '0000-0099' WHEN level<250 THEN '0100-0249' WHEN level<500 THEN '0250-0499'
		  WHEN level<700 THEN '0500-0699' WHEN level<900 THEN '0700-0899' WHEN level<1100 THEN '0900-1099'
		  WHEN level<1300 THEN '1100-1299' WHEN level<1500 THEN '1300-1499' WHEN level<1700 THEN '1500-1699' ELSE '1700+' END band,
		  SUM(vocation IN (1,5)) ms, SUM(vocation IN (2,6)) ed, SUM(vocation IN (3,7)) rp, SUM(vocation IN (4,8)) ek,
		  SUM(vocation IN (9,10)) mk, COUNT(*) total
		FROM players WHERE account_id=$ACC GROUP BY band ORDER BY band;
		SELECT MAX(level) max_level, SUM(level BETWEEN 900 AND 1699) lvl_900_1699,
		  SUM(healthmax <> 185 + (level-1) * CASE WHEN vocation IN (4,8) THEN 15 WHEN vocation IN (1,2,5,6) THEN 5 ELSE 10 END) bad_hp,
		  SUM(cap <> 470 + (level-1) * CASE WHEN vocation IN (4,8,9,10) THEN 25 WHEN vocation IN (3,7) THEN 20 ELSE 10 END) bad_cap
		FROM players WHERE account_id=$ACC;"
}

case "$MODE" in
apply)
	guard_stopped
	guard_roster "$DB_NAME"
	dump --single-transaction --complete-insert --skip-triggers --default-character-set=utf8mb3 \
		"$DB_NAME" players --where="account_id=$ACC" > "$OUT_DIR/backup_players_pre_476.sql"
	make_before "$DB_NAME" "$OUT_DIR/28_bot_level_redistribution_1800.before.live.sql"
	echo "backup + rollback in $OUT_DIR"
	my "$DB_NAME" < "$SQL" > "$OUT_DIR/apply_output.txt"
	verify "$DB_NAME" | tee "$OUT_DIR/verify_after.txt"
	;;
rollback)
	BEFORE="${2:?rollback needs the .before.sql path}"
	guard_stopped
	my "$DB_NAME" < "$BEFORE"
	verify "$DB_NAME"
	;;
dryrun)
	SCRATCH="${2:-${DB_NAME}_lvldry}"
	case "$SCRATCH" in *_lvldry) ;; *) echo "scratch db must end in _lvldry (safety)"; exit 5;; esac
	[ "$SCRATCH" != "$DB_NAME" ] || { echo "scratch == live db"; exit 5; }
	my -e "DROP DATABASE IF EXISTS \`$SCRATCH\`; CREATE DATABASE \`$SCRATCH\`;
		CREATE TABLE \`$SCRATCH\`.players LIKE \`$DB_NAME\`.players;
		INSERT INTO \`$SCRATCH\`.players SELECT * FROM \`$DB_NAME\`.players WHERE account_id=$ACC;"
	echo "== copied $(my -N -B "$SCRATCH" -e "SELECT COUNT(*) FROM players") bot rows into $SCRATCH"
	guard_roster "$SCRATCH"
	my -N -B "$SCRATCH" -e "SELECT $COLS FROM players ORDER BY id" > "$OUT_DIR/scratch_before.tsv"
	make_before "$SCRATCH" "$OUT_DIR/28_bot_level_redistribution_1800.before.live.sql"
	echo "== BEFORE"; verify "$SCRATCH"
	my "$SCRATCH" < "$SQL" > /dev/null
	echo "== AFTER"; verify "$SCRATCH" | tee "$OUT_DIR/verify_after.txt"
	# Columns the migration must not touch: id, name, looktype, town, skills.
	my -N -B "$SCRATCH" -e "SELECT id,name,looktype,town_id,maglevel,skill_sword FROM players ORDER BY id" > "$OUT_DIR/scratch_after_keys.tsv"
	cut -f1,10-14 "$OUT_DIR/scratch_before.tsv" | diff - "$OUT_DIR/scratch_after_keys.tsv" >/dev/null \
		&& echo "== ids/names/looks/towns/skills unchanged: OK" || { echo "== UNTOUCHED COLUMNS CHANGED"; exit 6; }
	first="$(my -N -B "$SCRATCH" -e "SELECT $COLS FROM players ORDER BY id" | md5sum)"
	my "$SCRATCH" < "$SQL" > /dev/null
	again="$(my -N -B "$SCRATCH" -e "SELECT $COLS FROM players ORDER BY id" | md5sum)"
	[ "$first" = "$again" ] && echo "== idempotent re-apply: OK" || { echo "== re-apply changed rows"; exit 7; }
	my "$SCRATCH" < "$OUT_DIR/28_bot_level_redistribution_1800.before.live.sql"
	rolled="$(my -N -B "$SCRATCH" -e "SELECT $COLS FROM players ORDER BY id" | diff "$OUT_DIR/scratch_before.tsv" - | grep -c '^[<>]' || true)"
	echo "== ROLLBACK leaves $rolled differing lines vs the copy (expected 0)"
	[ "$rolled" -eq 0 ] || exit 8
	my -e "DROP DATABASE \`$SCRATCH\`;"
	echo "== dropped $SCRATCH. DRY RUN OK"
	;;
*)
	echo "usage: $0 apply | dryrun [SCRATCH_DB] | rollback BEFORE_SQL"; exit 1;;
esac
