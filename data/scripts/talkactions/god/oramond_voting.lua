-- Fork only: GM test helper for the Rathleton voting (data-otservbr-global/lib/quests/oramond_voting.lua).
--   /oramond status                          period, next count, tallies, standing results
--   /oramond vote <topic> <option> <n>       add n votes to the open tally (no player involved)
--   /oramond count                           count now, as if the period had ended
--   /oramond set <topic> <option>            set a standing result and apply it
--   /oramond rights|cast|rank <n> [player]   set a player's voting rights, votes cast or rank
--   /oramond where [player]                  a player's position, rights, votes cast and rank
--   /oramond botstatus|botvote <n>|botroll <minutes>  the simulated bot votes (data/scripts/bot_events/vote_sim.lua,
--                                            same as /botvotes status|cast|roll oramond): their state, n votes now by
--                                            the chances in config.lua, the votes of that many minutes now
-- Every reply is also logged as "[ORAMOND] ..." for the test harness.
local oramond = TalkAction("/oramond")

local function reply(player, text)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "[ORAMOND] " .. text)
	logger.info("[ORAMOND] {}", text)
end

local function optionIds(topicId)
	local ids = {}
	for _, option in ipairs(OramondVoting.topics[topicId].options) do
		ids[#ids + 1] = option.id
	end
	return ids
end

local function statusLines()
	local store = kv.scoped("oramond-voting")
	local lines = { string.format("period open=%s current=%d nextCount=%s", tostring(store:get("period")), OramondVoting.periodOf(), os.date("%Y-%m-%d %H:%M", OramondVoting.nextCount())) }
	for _, topicId in ipairs(OramondVoting.topicOrder) do
		local tally = {}
		for _, id in ipairs(optionIds(topicId)) do
			tally[#tally + 1] = string.format("%s=%d", id, OramondVoting.getVotes(topicId, id))
		end
		lines[#lines + 1] = string.format("%s result=%s tally %s", topicId, OramondVoting.getResult(topicId), table.concat(tally, " "))
	end
	return lines
end

function oramond.onSay(player, words, param)
	logCommand(player, words, param)
	local args = param:split(" ")
	local cmd = (args[1] or "status"):lower()

	if cmd == "" or cmd == "status" then
		for _, line in ipairs(statusLines()) do
			reply(player, line)
		end
	elseif cmd == "vote" or cmd == "set" then
		local topicId, optionId = (args[2] or ""):lower(), (args[3] or ""):lower()
		local topic = OramondVoting.topics[topicId]
		if not topic or not table.contains(optionIds(topicId), optionId) then
			reply(player, string.format("usage: /oramond %s <%s> <option>%s", cmd, table.concat(OramondVoting.topicOrder, "|"), cmd == "vote" and " <n>" or ""))
			return true
		end
		if cmd == "set" then
			kv.scoped("oramond-voting"):scoped("result"):set(topicId, optionId)
			OramondVoting.apply()
			reply(player, string.format("set %s=%s: %s", topicId, optionId, OramondVoting.resultLine(topicId)))
		else
			local n = tonumber(args[4] or "") or 1
			local tally = kv.scoped("oramond-voting"):scoped("tally"):scoped(topicId)
			tally:set(optionId, (tally:get(optionId) or 0) + n)
			reply(player, string.format("vote %s %s +%d -> %d", topicId, optionId, n, OramondVoting.getVotes(topicId, optionId)))
		end
	elseif cmd == "count" then
		OramondVoting.update(true)
		for _, topicId in ipairs(OramondVoting.topicOrder) do
			reply(player, string.format("counted %s: %s", topicId, OramondVoting.resultLine(topicId)))
		end
	elseif cmd == "rights" or cmd == "cast" or cmd == "rank" then
		local n = tonumber(args[2] or "")
		local name = table.concat(args, " ", 3):trim()
		local target = name == "" and player or Player(name)
		if not n or not target then
			reply(player, string.format("usage: /oramond %s <n> [player]", cmd))
			return true
		end
		local storage = cmd == "rights" and Storage.Quest.U10_50.OramondQuest.VotingPoints or cmd == "cast" and Storage.HeroRathleton.VotesCasted or Storage.HeroRathleton.Rank
		target:setStorageValue(storage, n)
		reply(player, string.format("%s %s=%d (rights=%d cast=%d rank=%d)", target:getName(), cmd, n, OramondVoting.getVotingRights(target), OramondVoting.getVotesCast(target), OramondVoting.getRank(target)))
	elseif cmd == "where" then
		local name = table.concat(args, " ", 2):trim()
		local target = name == "" and player or Player(name)
		if not target then
			reply(player, "player not online")
			return true
		end
		local pos = target:getPosition()
		reply(player, string.format("where %s (%d,%d,%d) rights=%d cast=%d rank=%d", target:getName(), pos.x, pos.y, pos.z, OramondVoting.getVotingRights(target), OramondVoting.getVotesCast(target), OramondVoting.getRank(target)))
	elseif cmd == "botstatus" or cmd == "botvote" or cmd == "botroll" then
		local verbs = { botstatus = "status", botvote = "cast", botroll = "roll" }
		for _, line in ipairs(BotVotes.command(string.format("%s oramond %s", verbs[cmd], args[2] or ""))) do
			reply(player, line)
		end
	else
		reply(player, "usage: /oramond status|vote|count|set|rights|cast|rank|where|botstatus|botvote|botroll")
	end
	return true
end

oramond:separator(" ")
oramond:groupType("god")
oramond:register()
