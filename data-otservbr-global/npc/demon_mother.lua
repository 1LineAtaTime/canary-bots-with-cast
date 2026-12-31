-- Demon Mother (Demon's Lullaby). Spawned only during the event by
-- data-otservbr-global/scripts/annual_events/demons_lullaby/demons_lullaby.lua (placed in the Jakundaf Desert, 32633,32121,7).
-- Dialogue: the official Demon's Lullaby quest details, Transcripts; sounds: Demon Mother.
local internalNpcName = "Demon Mother"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 35, -- demon
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "I want some days off." },
	{ text = "Oh no. Not again!" },
	{ text = "Where is this brat again?" },
}

local keywordHandler = KeywordHandler:new()
local npcHandler = NpcHandler:new(keywordHandler)

npcType.onThink = function(npc, interval)
	npcHandler:onThink(npc, interval)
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

local TOPIC_CHALLENGE, TOPIC_BABY = 1, 2

local function creatureSayCallback(npc, creature, type, message)
	local player = Player(creature)
	local playerId = player:getId()

	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end

	if MsgContains(message, "challenge") or MsgContains(message, "babysitter") then
		npcHandler:say({
			"I need some of you mortals to care for some of my children. They are only demon babies so it shouldn't be too hard, even for such limited creatures as you are. ...",
			"I'll hand you one of my babies and you'll take care of it. You can only care for one baby at a time. ...",
			"Demon babies are moody and spoilt. Each few hours it will request something from you and you will have to fulfil its wishes to keep it happy. It will let you know what it wants. ...",
			"Do whatever pleases the baby to satisfy it for a few hours. If you comply with its wishes often enough, it will become cheery. It might take a few days and don't think it's easy. ...",
			"Some of the baby's wishes might be exotic and others outright dangerous. But that is the fate of {babysitters} since the dawn of time. ...",
			"Bring my darlings back to me as soon as they are cheery. This phase will last for a while and it will be easy for me to keep an eye on them. ...",
			"If enough of your people help me and bring me my cheery darlings, I will be pleased and your world will be rewarded. ...",
			"If you fail though .. well, let's say you will not like this alternative. I can become really mean if I am mad and most demons owe me something! ...",
			"So are you up to this?",
		}, npc, creature, 100)
		npcHandler:setTopic(playerId, TOPIC_CHALLENGE)
	elseif MsgContains(message, "baby") then
		npcHandler:say("Are you here to bring one of my little darlings back to me?", npc, creature)
		npcHandler:setTopic(playerId, TOPIC_BABY)
	elseif MsgContains(message, "patience") then
		npcHandler:say("I have none. Ask me for a {challenge} or bring me a {baby}.", npc, creature)
	elseif MsgContains(message, "yes") then
		local topic = npcHandler:getTopic(playerId)
		npcHandler:setTopic(playerId, 0)
		if not DemonsLullaby then
			return true
		end
		if topic == TOPIC_CHALLENGE then
			local _, text = DemonsLullaby.give(player)
			npcHandler:say(text, npc, creature)
		elseif topic == TOPIC_BABY then
			local _, text = DemonsLullaby.giveBack(player)
			npcHandler:say(text, npc, creature)
		end
	elseif MsgContains(message, "no") then
		npcHandler:setTopic(playerId, 0)
		npcHandler:say("Pathetic.", npc, creature)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Greetings, meatbag. Speak quick, my {patience} is short.")
npcHandler:setMessage(MESSAGE_FAREWELL, "<Grumbles>")
npcHandler:setMessage(MESSAGE_WALKAWAY, "<Grumbles>")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
