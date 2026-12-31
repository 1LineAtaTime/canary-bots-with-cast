-- Rascalio, the Rascoohan ferryman (Nimmersatt's Lair). Spawned only while the event
-- runs by data-otservbr-global/scripts/annual_events/nimmersatt/nimmersatt.lua: one on the coast north of Carlin (32259,31642,7), one on
-- Banor's Eye. the official Nimmersatt's Lair quest details: "hi", "passage", "yes" brings players to the lair.
-- the official data has no transcript: every line here is OWN wording. The ride is free (own default: the official data names no
-- price). Nimmersatt.rascalioOffer / Nimmersatt.rascalioTravel decide where he rows to and who may go.
local internalNpcName = "Rascalio"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

-- the Rascoohan look (Tik'hi Tak'he's)
npcConfig.outfit = {
	lookType = 1378,
	lookHead = 0,
	lookBody = 0,
	lookLegs = 0,
	lookFeet = 0,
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

say({ "job" }, "I row brave folks over to Banor's Eye and back. Nimmersatt's hoard won't steal itself, you know.")
say({ "name" }, "Rascalio. Ferryman, treasure enthusiast, and not at all a thief.")
say({ "nimmersatt" }, "A dragon as greedy as they come. Right now it is distracted - the best time to breach its lair!")
say({ "heist" }, "Grab a snowball at the north end of the cave and throw it at the lava wall near the entrance. Again and again, until it breaks.")
say({ "snowball" }, "The snow heaps are at the north end of the cave. One snowball at a time, and it won't last long in your bag.")

local function creatureFrom(creature)
	return Player(creature)
end

local offered = {}

keywordHandler:addKeyword({ "passage" }, function(npc, creature)
	local player = creatureFrom(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	local text, ok = "I'm not going anywhere right now.", false
	if Nimmersatt and Nimmersatt.rascalioOffer then
		text, ok = Nimmersatt.rascalioOffer(npc, player)
	end
	offered[player:getId()] = ok or nil
	npcHandler:say(text, npc, creature)
	return true
end)

keywordHandler:addKeyword({ "yes" }, function(npc, creature)
	local player = creatureFrom(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if not offered[player:getId()] then
		return false
	end
	offered[player:getId()] = nil
	local text = "Hold on to your hat!"
	if Nimmersatt and Nimmersatt.rascalioTravel then
		text = Nimmersatt.rascalioTravel(npc, player)
	end
	npcHandler:say(text, npc, creature)
	npcHandler:removeInteraction(npc, creature)
	return true
end)

keywordHandler:addKeyword({ "no" }, function(npc, creature)
	local player = creatureFrom(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if offered[player:getId()] then
		offered[player:getId()] = nil
		npcHandler:say("Suit yourself.", npc, creature)
		return true
	end
	return false
end)

npcHandler:setMessage(MESSAGE_GREET, "Psst, |PLAYERNAME|! Looking for a {passage}?")
npcHandler:setMessage(MESSAGE_FAREWELL, "Keep your paws to yourself out there.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Keep your paws to yourself out there.")

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

npcType:register(npcConfig)
