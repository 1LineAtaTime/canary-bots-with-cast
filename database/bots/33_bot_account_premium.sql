-- 33_bot_account_premium.sql — the account that owns the bots stays premium.
--
-- Most attack spells are premium spells, and the server only looks at `lastday`, the end of the premium time.
-- Account 65000 was published with an end in February 2026, so with `freePremium = false` the bots of every
-- vocation lost those spells. The server also checks the date at every start (data/scripts/lib/bot_pool.lua).
-- Re-runnable.

UPDATE `accounts` SET `lastday` = 4102444800 WHERE `id` = 65000 AND `lastday` < 4102444800; -- 2100-01-01
