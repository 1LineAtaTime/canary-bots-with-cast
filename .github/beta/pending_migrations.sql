-- What the server's own migrations 60-62 (data-otservbr-global/migrations) do to a database WITHOUT player data
-- in it. The database job runs this on the upgraded release database before it compares it with a fresh install:
-- the release's upgrade files stop at db_version 59, and the server runs the rest at its first start.
-- Never part of an install or an upgrade: on a real database the server converts the players' Cyclopedia and
-- Forge data in these migrations.
INSERT IGNORE INTO `kv_store` (`key_name`,`timestamp`,`value`) VALUES
('cyclopedia.atomic.donations',UNIX_TIMESTAMP()*1000,0x0a257b2276657273696f6e223a312c226c6173745f646179223a302c226172656173223a7b7d7d),
('cyclopedia.atomic.migration-v1',UNIX_TIMESTAMP()*1000,0x0a0131);
ALTER TABLE `player_kills` ADD COLUMN `weight` DOUBLE NOT NULL DEFAULT 1;
UPDATE `server_config` SET `value` = '62' WHERE `config` = 'db_version';
