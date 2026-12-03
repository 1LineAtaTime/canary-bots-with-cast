-- /botguild command (#452): a guild leader or vice-leader invites a bot player into the guild, or removes one.
-- Usage:
--   /botguild invite <bot name>   — invite the bot (it accepts or declines by the bot-guild rules, then PMs you)
--   /botguild kick <bot name>     — remove a bot from your guild (it says goodbye in the guild channel)
--   /botguild list                — the bots in your guild
--   /botguild                     — show help
-- "!botguild" works too. The same as PMing the bot `ginvite` / `gkick` (bot_verb.cpp), which keep working.
--
-- Delegates to C++ BotEngine (bot_guild_player.cpp, `guilds playercmd`), which checks the rank, writes only
-- the bot's own invite/membership rows on the bot-DB worker and logs `[GUILD_PLAYER] cmd ...`.

local USAGE = "Usage: /botguild invite <bot name>  |  /botguild kick <bot name>  |  /botguild list"

local botGuild = TalkAction("/botguild", "!botguild")

function botGuild.onSay(player, words, param)
	local trimmed = (param or ""):match("^%s*(.-)%s*$")
	if trimmed == "" or trimmed:lower() == "help" then
		player:sendTextMessage(MESSAGE_STATUS, USAGE)
		return true
	end

	local sub, rest = trimmed:match("^(%S+)%s*(.-)$")
	sub = (sub or ""):lower()
	if sub == "add" or sub == "join" then
		sub = "invite"
	elseif sub == "remove" or sub == "exclude" then
		sub = "kick"
	end
	if sub ~= "invite" and sub ~= "kick" and sub ~= "list" then
		player:sendTextMessage(MESSAGE_STATUS, USAGE)
		return true
	end
	if sub ~= "list" and (rest == nil or rest == "") then
		player:sendTextMessage(MESSAGE_STATUS, USAGE)
		return true
	end
	if rest:find("[;|]") then
		player:sendCancelMessage("A bot name has no ';' or '|'.")
		return true
	end

	-- Command format: "guilds playercmd <player name>;<invite|kick|list>[;<bot name>]"
	local result = Game.botCommand("", "guilds playercmd " .. player:getName() .. ";" .. sub .. ";" .. rest, "talkaction")
	player:sendTextMessage(MESSAGE_STATUS, result)
	return true
end

botGuild:separator(" ")
botGuild:setDescription("[Usage]: /botguild invite <bot> | kick <bot> | list -- guild leader/vice: bot players in your guild")
botGuild:groupType("normal")
botGuild:register()
