-- Friedolin, the orange fan of Furb of Fun (The Colours of Magic). Spawned only
-- during the event by data-otservbr-global/scripts/annual_events/colours_of_magic/colours_of_magic.lua (Carlin, just south of the depot (32342,31794,7)).
-- Dialogue and sounds: Friedolin, the official Friedolin dialogue; the greeting is the official data's;
-- the outfit colours are our pick (the official data has no outfit). Every keyword is answered by ColoursOfMagic.npcTalk.
local internalNpcName = "Friedolin"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 128,
	lookHead = 77,
	lookBody = 77,
	lookLegs = 78,
	lookFeet = 77,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "Join us, orange is where the fun is!" },
	{ text = "Just for fun!" },
	{ text = "What's with that sad face? Do something FUN for a change!" },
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

local function creatureSayCallback(npc, creature, type, message)
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if ColoursOfMagic then
		ColoursOfMagic.npcTalk("friedolin", npc, Player(creature), message, npcHandler)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Why hello |PLAYERNAME|! I hope you're up to some serious FUN! Oh by the way, I have some {news} about the {contest}!")
npcHandler:setMessage(MESSAGE_FAREWELL, "Have fun!")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Have fun!")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
