-- Casper, Kurik's apprentice (Last Creep Standing). Spawned only while the event runs by
-- data-otservbr-global/scripts/annual_events/last_creep_standing/last_creep_standing.lua, in his room two floors under the stairs north of Darashia
-- (Casper: 129.237,126.108,9 = 33261,32364,9).
-- Lines: the official Last Creep Standing quest details (hi, change, reward) and Casper (job, challenge,
-- below, fastest, best, Kurik, name, rhyme, bye, the "not yet impressed" and "you've got your wand" answers).
-- OWN DEFAULT: the look (the official data calls him a jester: the jester outfit 273). LastCreep.casperChange /
-- LastCreep.casperReward decide who gets the Shapechanger and the Reward Box.
local internalNpcName = "Casper"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 273,
	lookHead = 77,
	lookBody = 94,
	lookLegs = 82,
	lookFeet = 114,
	lookAddons = 0,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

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

local function say(keywords, text)
	keywordHandler:addKeyword(keywords, StdModule.say, { npcHandler = npcHandler, text = text })
end

say({ "job" }, "To guide you in this challenge I was sent, Kurik asked me to and so I went.")
say({ "meetings" }, "To guide you in this challenge I was sent, Kurik asked me to and so I went.")
say({ "challenge" }, "Down below awaits you a quest. Soon we will learn who is the best.")
say({ "below" }, "Go down now and be attentive and quick. With the slow ones kicked out, only the fastest will stick.")
say({ "fastest" }, "If you are cunning and act smart, you might be lucky and get a reward.")
say({ "best" }, "Change you will and run around. Find your match or return to the ground.")
say({ "kurik" }, "Kurik the genius, Kurik the mad. Is the world hollow or is the world flat?")
say({ "name" }, "I'm a jester, I'm a fool. I have no name, though it'd be cool.")
say({ "rhyme" }, "A charming smile and a rhyme on my lips, I'll give the fools a few answers and tips.")

keywordHandler:addKeyword({ "change" }, function(npc, creature)
	local player = Player(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	local text = "You've got your wand. Now leave me be. I say farewell, away with thee."
	if LastCreep and LastCreep.casperChange then
		text = LastCreep.casperChange(npc, player)
	end
	npcHandler:say(text, npc, creature)
	return true
end)

keywordHandler:addKeyword({ "reward" }, function(npc, creature)
	local player = Player(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	local text = "I'm not yet impressed and just for the rhyme ask me again but another time."
	if LastCreep and LastCreep.casperReward then
		text = LastCreep.casperReward(npc, player)
	end
	npcHandler:say(text, npc, creature)
	return true
end)

npcHandler:setMessage(MESSAGE_GREET, "Hello and greetings! How I love our {meetings}!")
npcHandler:setMessage(MESSAGE_FAREWELL, "Goodbye to you, our meeting was cool. I yet have to guess if you or me is the fool.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Goodbye to you, our meeting was cool. I yet have to guess if you or me is the fool.")

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

npcType:register(npcConfig)
