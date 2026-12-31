-- 32_bot_pool.sql — which bots are set aside by a smaller botPoolSize.
--
-- The server compares the bot characters with botPoolSize / botMinLevel / botMaxLevel of config.lua at
-- every start (data/scripts/lib/bot_pool.lua). A bot that is not needed any more is listed here: it keeps
-- its items and houses, but is not loaded. The server also creates this table when it is missing.
-- Re-runnable.

CREATE TABLE IF NOT EXISTS `bot_pool_retired` (
  `player_id` INT NOT NULL,
  `retired_at` BIGINT NOT NULL DEFAULT 0,
  PRIMARY KEY (`player_id`),
  CONSTRAINT `bot_pool_retired_fk` FOREIGN KEY (`player_id`) REFERENCES `players` (`id`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
