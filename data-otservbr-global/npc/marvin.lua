local internalNpcName = "Marvin"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 2

npcConfig.outfit = {
	lookType = 132,
	lookHead = 38,
	lookBody = 109,
	lookLegs = 14,
	lookFeet = 57,
	lookAddons = 2,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

local keywordHandler = KeywordHandler:new()
local npcHandler = NpcHandler:new(keywordHandler)

-- Marvin reads the voting results aloud now and then.
local RESULT_SOUND_INTERVAL = 60 * 1000
local RESULT_SOUND_CHANCE = 50
local resultSoundTimer = 0

npcType.onThink = function(npc, interval)
	npcHandler:onThink(npc, interval)

	resultSoundTimer = resultSoundTimer + interval
	if resultSoundTimer >= RESULT_SOUND_INTERVAL then
		resultSoundTimer = 0
		if math.random(100) <= RESULT_SOUND_CHANCE then
			local topics = OramondVoting.topicOrder
			npc:say(OramondVoting.resultLine(topics[math.random(#topics)]), TALKTYPE_SAY)
		end
	end
end

npcType.onAppear = function(npc, creature)
	npcHandler:onAppear(npc, creature)
end

npcType.onDisappear = function(npc, creature)
	npcHandler:onDisappear(npc, creature)
end

npcType.onMove = function(npc, creature, fromPosition, toPosition)
	npcHandler:onMove(npc, creature, fromPosition, toPosition)
end

npcType.onSay = function(npc, creature, type, message)
	npcHandler:onSay(npc, creature, type, message)
end

npcType.onCloseChannel = function(npc, creature)
	npcHandler:onCloseChannel(npc, creature)
end

local TOPIC_NONE = 0
local TOPIC_FUNDING = 1
local TOPIC_FUNDING_AMOUNT = 2
local TOPIC_FUNDING_CONFIRM = 3
local TOPIC_CHOOSE_TOPIC = 10
local TOPIC_CHOOSE_OPTION = 11
local TOPIC_CHOOSE_AMOUNT = 12
local TOPIC_CONFIRM = 13

-- What each player is about to vote for: { topic = topicId, option = option, amount = n }
local ballots = {}

local function fundingPending(player)
	return player:getStorageValue(Storage.Quest.U10_50.DarkTrails.Mission07) == 1 and player:getStorageValue(Storage.Quest.U10_50.DarkTrails.Mission08) < 1
end

local function topicList(player)
	local words = {}
	for _, topicId in ipairs(OramondVoting.availableTopics(player)) do
		words[#words + 1] = topicId == "boss" and "{boss}es" or topicId == "raid" and "{raid}s" or "{" .. topicId .. "}"
	end
	if #words == 1 then
		return words[1]
	end
	return table.concat(words, ", ", 1, #words - 1) .. " or " .. words[#words]
end

local function greetCallback(npc, creature)
	local player = Player(creature)
	if fundingPending(player) then
		npcHandler:setMessage(MESSAGE_GREET, "Ah, you come just in time for the special voting about the most recent {funding} project. I guess you want to participate in it.")
	elseif OramondVoting.nextPromotion(player) then
		npcHandler:setMessage(MESSAGE_GREET, "Welcome back, |PLAYERNAME|! You gathered enough points to advance in your citizen rank. Ask me anytime for {promotion}. Tell me if you want to participate in a {voting}.")
	else
		npcHandler:setMessage(MESSAGE_GREET, "Greetings! I guess you are here for the {voting}.")
	end
	npcHandler:setTopic(player:getId(), TOPIC_NONE)
	return true
end

local function creatureSayCallback(npc, creature, type, message)
	local player = Player(creature)
	local playerId = player:getId()

	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end

	local topic = npcHandler:getTopic(playerId)
	local rights = OramondVoting.getVotingRights(player)

	-- Dark Trails: one vote for the funding of the archives.
	if MsgContains(message, "funding") then
		if fundingPending(player) and rights >= 1 then
			npcHandler:say({
				string.format("So far you earned %d votes. Each single vote can be spent on a different topic or you're also able to cast all your votes on one voting. ...", rights),
				"Well in the topic b you have the possibility to vote for the funding of the {archives}, import of bug {milk} or street {repairs}.",
			}, npc, creature)
			npcHandler:setTopic(playerId, TOPIC_FUNDING)
		else
			npcHandler:say("You can't vote yet.", npc, creature)
		end
	elseif topic == TOPIC_FUNDING and MsgContains(message, "archives") then
		npcHandler:say(string.format("How many of your %d votes do you want to cast?", rights), npc, creature)
		npcHandler:setTopic(playerId, TOPIC_FUNDING_AMOUNT)
	elseif topic == TOPIC_FUNDING_AMOUNT and MsgContains(message, "1") then
		npcHandler:say("Did I get that right: You want to cast 1 of your votes on funding the {archives}?", npc, creature)
		npcHandler:setTopic(playerId, TOPIC_FUNDING_CONFIRM)
	elseif topic == TOPIC_FUNDING_CONFIRM and MsgContains(message, "yes") then
		if OramondVoting.spendVotingRights(player, 1) then
			player:setStorageValue(Storage.HeroRathleton.VotesCasted, OramondVoting.getVotesCast(player) + 1)
		end
		player:setStorageValue(Storage.Quest.U10_50.DarkTrails.Mission08, 1)
		npcHandler:say("Thanks, you successfully cast your vote. Feel free to continue gathering votes by helping the city! Farewell.", npc, creature)
		npcHandler:setTopic(playerId, TOPIC_NONE)

	-- Voting on the topics of the magistrate.
	elseif MsgContains(message, "voting") then
		npcHandler:say("I'm responsible for overseeing the voting process. Are you here to {learn} more about the voting, your {amount} of voting rights, your citizen rank {status} or do you want to vote on a {topic}?", npc, creature)
		npcHandler:setTopic(playerId, TOPIC_NONE)
	elseif MsgContains(message, "learn") or MsgContains(message, "background") then
		npcHandler:say({
			"All citizens may vote on what should be done. The number of votes a person may spend is determined by the contribution of that person to the city's prosperity. ...",
			"Every other week the votes are counted and the most popular choice of each {topic} is carried out until the next count. The results are posted on the board next to me. ...",
			"The more votes you cast, the higher your citizen rank. Ask me about your {status} to learn more.",
		}, npc, creature)
	elseif MsgContains(message, "amount") then
		npcHandler:say(string.format("So far you earned %d votes that you can cast.", rights), npc, creature)
	elseif MsgContains(message, "status") then
		local rank = OramondVoting.ranks[OramondVoting.getRank(player)]
		local text = rank and string.format("Your current citizen rank is %s.", rank.name) or "Currently, you have no citizen rank."
		local nextRank = OramondVoting.ranks[OramondVoting.getRank(player) + 1]
		if OramondVoting.nextPromotion(player) then
			text = text .. " You can ask me for a {promotion}."
		elseif nextRank then
			text = text .. string.format(" You cast %d votes so far, you need %d for the next promotion.", OramondVoting.getVotesCast(player), nextRank.votes)
		end
		npcHandler:say(text, npc, creature)
	elseif MsgContains(message, "promotion") then
		local newRank = OramondVoting.promote(player)
		local nextRank = OramondVoting.ranks[OramondVoting.getRank(player) + 1]
		if newRank then
			npcHandler:say(string.format("You cast %d votes. I will promote your citizen rank to %s. Congratulations, %s! From now on, you can cast your votes on new topics.", OramondVoting.getVotesCast(player), newRank.name, player:getName()), npc, creature)
		elseif not nextRank then
			npcHandler:say("You already hold the highest citizen rank I can grant.", npc, creature)
		else
			npcHandler:say(string.format("You cast %d votes so far, you need %d for the next promotion.", OramondVoting.getVotesCast(player), nextRank.votes), npc, creature)
		end
	elseif MsgContains(message, "topic") then
		npcHandler:say(string.format("Today you might vote for a %s.", topicList(player)), npc, creature)
		npcHandler:setTopic(playerId, TOPIC_CHOOSE_TOPIC)
	elseif topic == TOPIC_CHOOSE_OPTION and ballots[playerId] and OramondVoting.matchOption(ballots[playerId].topic, message) then
		ballots[playerId].option = OramondVoting.matchOption(ballots[playerId].topic, message)
		npcHandler:say(string.format("How many of your %d votes do you want to cast?", rights), npc, creature)
		npcHandler:setTopic(playerId, TOPIC_CHOOSE_AMOUNT)
	elseif topic ~= TOPIC_CHOOSE_AMOUNT and topic ~= TOPIC_CONFIRM and OramondVoting.matchTopic(message) then
		local topicId = OramondVoting.matchTopic(message)
		if OramondVoting.getRank(player) < OramondVoting.getTopic(topicId).rank then
			npcHandler:say("Your citizen rank does not allow you to vote on this topic yet. Ask me about your {status}.", npc, creature)
			npcHandler:setTopic(playerId, TOPIC_NONE)
		elseif rights < 1 then
			npcHandler:say("You have no votes left. Feel free to gather votes by helping the city!", npc, creature)
			npcHandler:setTopic(playerId, TOPIC_NONE)
		else
			ballots[playerId] = { topic = topicId }
			npcHandler:say({
				string.format("So far you earned %d votes. Each single vote can be spent on a different topic, but you can also cast all your votes on one voting. ...", rights),
				OramondVoting.getTopic(topicId).intro,
			}, npc, creature)
			npcHandler:setTopic(playerId, TOPIC_CHOOSE_OPTION)
		end
	elseif topic == TOPIC_CHOOSE_AMOUNT and ballots[playerId] then
		local amount = tonumber(message:match("%d+"))
		if not amount or amount < 1 or amount > rights then
			npcHandler:say(string.format("You can cast between 1 and %d votes.", rights), npc, creature)
		else
			ballots[playerId].amount = amount
			npcHandler:say(string.format("Did I get that right: You want to cast %d of your votes on %s?", amount, ballots[playerId].option.name), npc, creature)
			npcHandler:setTopic(playerId, TOPIC_CONFIRM)
		end
	elseif topic == TOPIC_CONFIRM and ballots[playerId] and MsgContains(message, "yes") then
		local ballot = ballots[playerId]
		if OramondVoting.castVotes(player, ballot.topic, ballot.option.id, ballot.amount) then
			npcHandler:say("Thanks, you successfully cast your vote. Feel free to continue gathering votes by helping the city! Farewell.", npc, creature)
		else
			npcHandler:say("You do not have that many votes left.", npc, creature)
		end
		ballots[playerId] = nil
		npcHandler:setTopic(playerId, TOPIC_NONE)
	elseif topic == TOPIC_CONFIRM and MsgContains(message, "no") then
		npcHandler:say("As you wish. Your votes remain with you.", npc, creature)
		ballots[playerId] = nil
		npcHandler:setTopic(playerId, TOPIC_NONE)
	end

	return true
end

npcHandler:setCallback(CALLBACK_GREET, greetCallback)
npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

-- npcType registering the npcConfig table
npcType:register(npcConfig)
