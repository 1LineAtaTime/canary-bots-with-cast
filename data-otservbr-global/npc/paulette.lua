-- Paulette, the violet fan of Feiz of Power (The Colours of Magic). Spawned only
-- during the event by data-otservbr-global/scripts/annual_events/colours_of_magic/colours_of_magic.lua (Thais, next to the potion shop (32399,32215,7)).
-- Dialogue and sounds: Paulette, the official Paulette dialogue; the greeting is the official data's (own wording: the official data has none);
-- the outfit colours are our pick (the official data has no outfit). Every keyword is answered by ColoursOfMagic.npcTalk.
local internalNpcName = "Paulette"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 136,
	lookHead = 90,
	lookBody = 90,
	lookLegs = 109,
	lookFeet = 90,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "I GOT THE POWER!" },
	{ text = "Join us, go for violet!" },
	{ text = "Choose the wizard of power to gain power yourself!" },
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
		ColoursOfMagic.npcTalk("paulette", npc, Player(creature), message, npcHandler)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Welcome |PLAYERNAME|! Power is what you seek, I can tell! Oh by the way, I have some {news} about the {contest}!")
npcHandler:setMessage(MESSAGE_FAREWELL, "Stay powerful.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Stay powerful.")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
