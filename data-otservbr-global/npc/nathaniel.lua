-- Nathaniel, the green fan of Fern of Nature (The Colours of Magic). Spawned only
-- during the event by data-otservbr-global/scripts/annual_events/colours_of_magic/colours_of_magic.lua (Venore, just south of the boat (32953,32054,6)).
-- Dialogue and sounds: Nathaniel, the official Nathaniel dialogue; the greeting is the official data's;
-- the outfit colours are our pick (the official data has no outfit). Every keyword is answered by ColoursOfMagic.npcTalk.
local internalNpcName = "Nathaniel"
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
	lookHead = 82,
	lookBody = 82,
	lookLegs = 101,
	lookFeet = 82,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "Green is the colour of life." },
	{ text = "Preserving nature in its purest form." },
	{ text = "Leaves, bushes, meadows... green is my colour!" },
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
		ColoursOfMagic.npcTalk("nathaniel", npc, Player(creature), message, npcHandler)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Greetings |PLAYERNAME|! You look like a friend of nature! Oh by the way, I have some {news} about the {contest}!")
npcHandler:setMessage(MESSAGE_FAREWELL, "Farewell friend.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Farewell friend.")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
