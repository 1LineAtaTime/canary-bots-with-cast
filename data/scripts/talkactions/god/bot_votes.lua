-- Fork only: GM command for the simulated bot votes (data/scripts/bot_events/vote_sim.lua).
--   /botvotes status [poll]              every poll: chance, open or closed, tally, the chance of each option
--   /botvotes roll <poll> <minutes>      the votes of that many minutes, now (the poll's own clock is not touched)
--   /botvotes cast <poll> <n>            n votes now, options by the chances in config.lua
--   /botvotes add <poll> <option> <n>    n votes for one option now
-- Polls: oramond, colours, bewitched, lullaby, vintage, anniversary. Every reply is logged as "[BOT_VOTES] ...".
local botVotes = TalkAction("/botvotes")

function botVotes.onSay(player, words, param)
	logCommand(player, words, param)
	for _, line in ipairs(BotVotes.command(param)) do
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "[BOT_VOTES] " .. line)
	end
	return true
end

botVotes:separator(" ")
botVotes:groupType("god")
botVotes:register()
