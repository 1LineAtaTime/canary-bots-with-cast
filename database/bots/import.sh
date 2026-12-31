#!/usr/bin/env bash
# ============================================================================
# import.sh — load the bot schema + data into a Crystal Server database.
# ----------------------------------------------------------------------------
# Prerequisite: the main `schema.sql` (repo root) must already be imported into
# the target database. This script then creates the bot tables and loads the
# bundled bot data (god account, bot account, GOD character, and all bot players
# + market price reference and house data), in foreign-key order.
#
# NOTE: hunt scripts, waypoints, city routes, POIs, equipment and town mapping are
# NOT imported here — since the BOT_CSV migration they live in data/bot/authored/*.csv
# and are read straight from the repo by the engine. Nothing to load.
#
# Usage:
#   ./import.sh                 # uses the defaults below (local install)
#   DB_HOST=127.0.0.1 DB_USER=root DB_PASS=secret DB_NAME=crystal ./import.sh
#   WORLD_ID=2 ./import.sh      # multi-world: the data loads into world 1; WORLD_ID re-tags the
#                               # bot players, houses, house lists, tile_store and bot_house_origin* rows afterwards
#
# Without a shell: `mysql -u root -p crystal < crystal_bots.sql` does the same (world 1).
#
# Import into a FRESH database: the data uses plain INSERTs, so importing twice into the
# same database fails on duplicate keys.
#
# FILES lists what a fresh install runs, in order. A file added after the first release is
# listed after crystal_bots.sql and is safe on an existing database (the release's SQL zip
# applies the new ones as the upgrade).
# ============================================================================
set -euo pipefail

DB_HOST="${DB_HOST:-127.0.0.1}"
DB_PORT="${DB_PORT:-3306}"
DB_USER="${DB_USER:-root}"
DB_PASS="${DB_PASS:-}"
DB_NAME="${DB_NAME:-crystal}"
WORLD_ID="${WORLD_ID:-1}"

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

mysql_args=(-h "$DB_HOST" -P "$DB_PORT" -u "$DB_USER")
[ -n "$DB_PASS" ] && mysql_args+=("-p$DB_PASS")
mysql_args+=("$DB_NAME")

run() {
  echo ">> importing $1"
  case "$1" in
    *.gz) gzip -dc "$DIR/$1" | mysql "${mysql_args[@]}" ;;
    *)    mysql "${mysql_args[@]}" < "$DIR/$1" ;;
  esac
}

FILES=(
  00_bot_schema.sql
  01_accounts.sql
  02_players.sql
  03_player_storage.sql
  11_bot_market_item_prices.sql
  14_houses.sql
  15_tile_store.sql
  16_runtime_compatibility.sql
  23_bot_onlinetime_reset.sql
  24_bot_state_persistence_saved_at.sql
  25_bot_hunt_danger.sql
  26_monk_conversion.sql
  27_bot_state_persistence_adv_trip.sql
  28_bot_level_redistribution_1800.sql
  29_bot_hirelings.sql
  30_first_start.sql
  31_bot_account_password.sql
)

for f in "${FILES[@]}"; do run "$f"; done

if [ "$WORLD_ID" != "1" ]; then
  echo ">> re-tagging the imported bot rows to world $WORLD_ID"
  mysql "${mysql_args[@]}" <<SQL
UPDATE \`players\` SET \`world_id\` = $WORLD_ID WHERE \`account_id\` IN (1, 65000);
UPDATE \`houses\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
UPDATE \`house_lists\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
UPDATE \`tile_store\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
UPDATE \`market_offers\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1 AND \`player_id\` IN (SELECT \`id\` FROM \`players\` WHERE \`account_id\` = 65000);
UPDATE \`bot_hunt_danger\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
UPDATE \`bot_hunt_script_stats\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
UPDATE \`bot_house_origin\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
UPDATE \`bot_house_origin_items\` SET \`world_id\` = $WORLD_ID WHERE \`world_id\` = 1;
SQL
fi

echo "Done. Bot data imported into '$DB_NAME'. Default admin login: @god / god12345 (change it)."
