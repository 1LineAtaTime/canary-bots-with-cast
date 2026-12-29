-- 29_bot_hirelings.sql — the house hirelings of the bot-owned houses, as on Canary.
--
-- On Canary these rows were made at runtime by the GOD talkactions /houseingest (hirelings seen in
-- the captured houses) and /housebackfill (5% of backfilled houses), and never reached the release
-- SQL, so a fresh import (Crystal, the local/portable launcher) had houses but no hirelings.
-- Exported 2026-12-13 from the live Canary DB: 34 hirelings, 30 owners; every owner owns the same
-- house in 14_houses.sql, so the positions are inside the owner's own house. Names are NOT the live
-- ones: those came from houses captured on another server and could be real players' names, so each
-- hireling takes the next name from /housebackfill's SELLER_NAMES pool (all unique).
-- Crystal spawns them at startup (data/libs/systems/hireling.lua, joined on players.world_id).
--
-- Also unlocks every hireling skill + outfit for every bot (KV, value 0x3001 = bool true), the
-- same thing /housebackfill's unlockAllBotKVs() does, so each hireling has its full seller catalog.
-- Re-runnable: nothing is added if the bots have hirelings, KV rows are INSERT IGNORE. The ids and the KV
-- timestamp are the same on every database, because the beta build compares a fresh and an upgraded one
-- row by row.

INSERT INTO `player_hirelings`
  (`player_id`,`name`,`active`,`sex`,`posx`,`posy`,`posz`,`lookbody`,`lookfeet`,`lookhead`,`looklegs`,`looktype`)
SELECT v.* FROM (
  SELECT 65200 AS player_id, 'Alfonso Goldhand' AS name, 1 AS active, 2 AS sex, 32713 AS posx, 31648 AS posy, 6 AS posz, 76 AS lookbody, 101 AS lookfeet, 2 AS lookhead, 105 AS looklegs, 75 AS looktype
  UNION ALL SELECT 65200, 'Beatrice Silvercoin', 1, 2, 32709, 31646, 7, 88, 78, 58, 87, 75
  UNION ALL SELECT 65004, 'Cedric Coinpurse', 1, 1, 32380, 31805, 7, 19, 85, 95, 95, 1112
  UNION ALL SELECT 65679, 'Dagmar Wares', 1, 1, 32393, 31800, 6, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65415, 'Edwin Pricegoode', 1, 1, 32332, 32222, 7, 87, 90, 90, 87, 1108
  UNION ALL SELECT 65441, 'Freya Marketwise', 1, 1, 32340, 32210, 7, 101, 94, 78, 120, 1130
  UNION ALL SELECT 65951, 'Gunnar Stockpile', 1, 1, 32279, 32256, 7, 101, 94, 78, 120, 1114
  UNION ALL SELECT 65907, 'Helga Coinwise', 1, 1, 32357, 32258, 6, 0, 0, 0, 0, 1112
  UNION ALL SELECT 65314, 'Ivar Brassbalance', 1, 1, 32414, 32224, 7, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65490, 'Jorund Fairtrade', 1, 1, 32893, 32060, 6, 101, 94, 78, 120, 1126
  UNION ALL SELECT 65124, 'Kira Whitewares', 1, 1, 32962, 32045, 6, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65173, 'Lothar Stonemark', 1, 1, 32944, 32059, 5, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65211, 'Magnus Goldfist', 1, 1, 32980, 32065, 7, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65593, 'Nora Brightcoin', 1, 1, 32988, 32114, 5, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65374, 'Olaf Goodbargain', 1, 2, 32989, 32096, 6, 121, 79, 79, 47, 1113
  UNION ALL SELECT 65803, 'Petra Sharptongue', 1, 2, 32973, 32097, 7, 101, 94, 78, 120, 1107
  UNION ALL SELECT 65678, 'Quentin Honestworks', 1, 1, 32925, 32122, 6, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65249, 'Ragnar Goodweight', 1, 2, 33213, 31838, 7, 101, 94, 78, 120, 1107
  UNION ALL SELECT 65794, 'Sigrid Fairmeasure', 1, 1, 33231, 31877, 7, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65572, 'Thorvald Truepay', 1, 1, 33235, 31852, 7, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65587, 'Ulf Sellstone', 1, 1, 33238, 31850, 6, 114, 38, 116, 132, 1108
  UNION ALL SELECT 65870, 'Vera Trinketmaker', 1, 1, 33231, 31811, 6, 114, 78, 95, 95, 1116
  UNION ALL SELECT 65079, 'Wulfric Boltsmith', 1, 1, 32770, 31176, 5, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65079, 'Xandra Coinstack', 1, 2, 32770, 31176, 6, 101, 94, 78, 120, 1107
  UNION ALL SELECT 65094, 'Ymir Greentrade', 1, 1, 32771, 31165, 6, 101, 94, 78, 120, 1132
  UNION ALL SELECT 65224, 'Zara Bluebargain', 1, 1, 32836, 31240, 7, 44, 114, 0, 115, 1114
  UNION ALL SELECT 65234, 'Bjorn Redgold', 1, 1, 32768, 31212, 7, 90, 82, 114, 86, 1132
  UNION ALL SELECT 65311, 'Astrid Stonepenny', 1, 1, 33240, 32474, 7, 101, 94, 78, 120, 1132
  UNION ALL SELECT 65311, 'Erik Quickdeal', 1, 1, 33238, 32471, 7, 101, 94, 78, 120, 1132
  UNION ALL SELECT 65311, 'Greta Wool-Trader', 1, 1, 33239, 32471, 7, 101, 94, 78, 120, 1132
  UNION ALL SELECT 65337, 'Halvar Stoutpurse', 1, 1, 33224, 32472, 7, 101, 94, 78, 120, 1108
  UNION ALL SELECT 65577, 'Ingrid Heavycoin', 1, 2, 33213, 32441, 7, 101, 94, 78, 120, 1107
  UNION ALL SELECT 65380, 'Kjeld Lightpocket', 1, 2, 33090, 32823, 6, 76, 94, 0, 114, 1111
  UNION ALL SELECT 65005, 'Leif Fastsale', 1, 1, 32270, 32825, 7, 87, 95, 78, 87, 1118
) v
INNER JOIN `players` p ON p.`id` = v.player_id
WHERE NOT EXISTS (
  SELECT 1 FROM `player_hirelings` h INNER JOIN `players` b ON b.`id` = h.`player_id` WHERE b.`account_id` = 65000
)
ORDER BY v.player_id, v.name;

INSERT IGNORE INTO `kv_store` (`key_name`, `timestamp`, `value`)
SELECT CONCAT('player.', p.`id`, '.', k.s), 1797120000000, 0x3001
FROM `players` p
CROSS JOIN (
  SELECT 'hireling-outfits.banker' AS s UNION ALL SELECT 'hireling-outfits.bonelord'
  UNION ALL SELECT 'hireling-outfits.cooker' UNION ALL SELECT 'hireling-outfits.dragon'
  UNION ALL SELECT 'hireling-outfits.ferumbras' UNION ALL SELECT 'hireling-outfits.hydra'
  UNION ALL SELECT 'hireling-outfits.servant' UNION ALL SELECT 'hireling-outfits.steward'
  UNION ALL SELECT 'hireling-outfits.trader' UNION ALL SELECT 'hireling-skills.banker'
  UNION ALL SELECT 'hireling-skills.cooker' UNION ALL SELECT 'hireling-skills.steward'
  UNION ALL SELECT 'hireling-skills.trader'
) k
WHERE p.`account_id` = 65000;

-- Verify: SELECT COUNT(*), COUNT(DISTINCT player_id) FROM player_hirelings;   -- 34, 30
--         SELECT COUNT(*) FROM kv_store WHERE key_name LIKE 'player.%.hireling-%';
