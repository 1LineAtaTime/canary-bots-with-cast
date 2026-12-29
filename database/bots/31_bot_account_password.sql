-- 31_bot_account_password.sql — nobody logs in to the account that owns the bots.
--
-- Account 65000 (bot@localhost) was published with the password "god", so anyone could log in to it on a
-- server that kept it. '*' is not a password hash: no password matches it. The server loads the bots
-- without a login, so they are not affected. A password that the owner chose is kept.
-- Re-runnable.

UPDATE `accounts` SET `password` = '*' WHERE `id` = 65000 AND `password` IN (SHA1('god'), SHA1('botaccount'));
