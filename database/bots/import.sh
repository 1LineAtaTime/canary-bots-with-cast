#!/usr/bin/env bash
# ============================================================================
# import.sh — load the bot schema + data into a Canary database.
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
#   DB_HOST=127.0.0.1 DB_USER=root DB_PASS=secret DB_NAME=canary ./import.sh
#
# Re-runnable: schema uses CREATE TABLE IF NOT EXISTS, but the data files use
# plain INSERTs — importing twice into the same DB will fail on duplicate keys.
# Import into a FRESH database.
# ============================================================================
set -euo pipefail

DB_HOST="${DB_HOST:-127.0.0.1}"
DB_PORT="${DB_PORT:-3306}"
DB_USER="${DB_USER:-root}"
DB_PASS="${DB_PASS:-}"
DB_NAME="${DB_NAME:-canary}"

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

mysql_args=(-h "$DB_HOST" -P "$DB_PORT" -u "$DB_USER")
[ -n "$DB_PASS" ] && mysql_args+=("-p$DB_PASS")
mysql_args+=("$DB_NAME")

run() {
  echo ">> importing $1"
  mysql "${mysql_args[@]}" < "$DIR/$1"
}

# Order matters: schema first, then parents before children (FKs).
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
  32_bot_pool.sql
  33_bot_account_premium.sql
)

for f in "${FILES[@]}"; do run "$f"; done

# Keep new account/character registrations clear of the seeded bot id space.
echo ">> bumping AUTO_INCREMENT past the bot id range"
mysql "${mysql_args[@]}" <<'SQL'
ALTER TABLE `accounts` AUTO_INCREMENT = 65001;
ALTER TABLE `players`  AUTO_INCREMENT = 66100;
SQL

echo "Done. Bot data imported into '$DB_NAME'. Default admin login: @god / god12345 (change it)."
