-- 30_first_start.sql — a new server has nothing to convert.
--
-- The game migrations (data-otservbr-global/scripts/game_migrations) and the quest key renames
-- (data-otservbr-global/startup/tables/storage_keys_update.lua) turn data of OLD servers into today's
-- form. On a fresh database they ran over all 998 characters at the first start, one by one, which took
-- several minutes and damaged the bots: the achievement migration reads the storages 30001 and up as old
-- achievements, but 30009 and 30060 are the wagon ticket and the shrine entrance today, so 512 bots
-- lost their ticket and got an achievement instead.
--
-- This marks what exists today as done. A migration that is added later is not in the list and runs as
-- usual. A server that was started before has these marks already, then nothing changes.
-- The timestamps are fixed: the beta build compares a fresh and an upgraded database row by row.
-- Re-runnable: INSERT IGNORE.

INSERT IGNORE INTO `kv_store` (`key_name`, `timestamp`, `value`) VALUES -- 0x3001 = true
  ('migrations.20231128213158_move_hireling_data_to_kv', 1798156800000, 0x3001),
  ('migrations.20241708000535_move_achievement_to_kv', 1798156800000, 0x3001),
  ('migrations.20241708362079_move_vip_system_to_kv', 1798156800000, 0x3001),
  ('migrations.20241715984294_quests_storages_to_kv', 1798156800000, 0x3001),
  ('migrations.20251737599334_reset_charms', 1798156800000, 0x3001);

-- GlobalStorage.KeysUpdate = QuestKeysUpdate[0].latest
INSERT IGNORE INTO `global_storage` (`key`, `value`) VALUES ('40000', '4');

-- Verify: SELECT COUNT(*) FROM kv_store WHERE key_name LIKE 'migrations.%';  -- 5
