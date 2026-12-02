-- #283: keep an Adventurer's Stone trip over a graceful restart.
--
-- `adv_trip` holds the trip of a bot that was on the Adventurer's Stone island when the server
-- stopped (NULL = no trip): 'v1;phase;routeIdx;idleAt;startTown;dwellLeftMs;mode;weapon;tx;ty;tz'.
-- At the next start activateBot resumes it ([ADVSTONE] restart resume) instead of teleporting the
-- bot to its home temple ([ADVSTONE] exit reason=restart_orphan).
--
-- OPTIONAL for the engine: it asks for the column once per load (SHOW COLUMNS, logs
-- `[ADVSTONE] persist column=0|1`) and leaves it out of every statement when it is missing, so an
-- engine built with #283 runs on a database without it (trips are then lost as before).
--
-- Idempotent (MySQL 8 and MariaDB): adds the column only if it is missing. Safe with canary up
-- (the table is tiny and only the bot engine writes it); a running engine picks the column up at
-- its next start.
SET @bot_has_adv_trip := (
  SELECT COUNT(*) FROM information_schema.COLUMNS
  WHERE TABLE_SCHEMA = DATABASE()
    AND TABLE_NAME = 'bot_state_persistence'
    AND COLUMN_NAME = 'adv_trip'
);
SET @bot_adv_trip_ddl := IF(@bot_has_adv_trip = 0,
  'ALTER TABLE `bot_state_persistence` ADD COLUMN `adv_trip` VARCHAR(96) DEFAULT NULL',
  'DO 0');
PREPARE bot_adv_trip_stmt FROM @bot_adv_trip_ddl;
EXECUTE bot_adv_trip_stmt;
DEALLOCATE PREPARE bot_adv_trip_stmt;
