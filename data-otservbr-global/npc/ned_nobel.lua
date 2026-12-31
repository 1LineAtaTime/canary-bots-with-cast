-- Ned Nobel: the New Year's season rocket seller (officially: Ned Nobel). Event-only: he has no
-- spawn in the world files; data-otservbr-global/scripts/annual_events/new_year/new_year.lua places him in Ab'Dendriel
-- while the "new_year" window is active and removes him afterwards. He sells the cheapest
-- Fireworks Rocket in Tibia (50 gp; Nienna asks 1000).
local internalNpcName = "Ned Nobel"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 2000
npcConfig.walkRadius = 2

npcConfig.outfit = {
	lookType = 128,
	lookHead = 79,
	lookBody = 94,
	lookLegs = 114,
	lookFeet = 76,
	lookAddons = 0,
}

npcConfig.flags = {
	floorchange = false,
	profession = "trader",
}
npcConfig.speechBubble = SPEECHBUBBLE_TRADE

npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "A prosperous new year!" },
	{ text = "Rockits for everyone! Come and have some fun!" },
}

npcConfig.shop = {
	{ itemName = "fireworks rocket", clientId = 6576, buy = 50 },
}
-- On buy npc shop message
npcType.onBuyItem = function(npc, player, itemId, subType, amount, ignore, inBackpacks, totalCost)
	npc:sellItem(player, itemId, amount, subType, 0, ignore, inBackpacks)
end
-- On sell npc shop message
npcType.onSellItem = function(npc, player, itemId, subtype, amount, ignore, name, totalCost)
	player:sendTextMessage(MESSAGE_TRADE, string.format("Sold %ix %s for %i gold.", amount, name, totalCost))
end
-- On check npc shop message (look item)
npcType.onCheckItem = function(npc, player, clientId, subType) end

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

local function endTalk(npc, creature)
	npcHandler:say("No, I will not tell you and now stop bothering me I have to work.", npc, creature)
	npcHandler:removeInteraction(npc, creature)
	return true
end

keywordHandler:addKeyword({ "name" }, StdModule.say, { npcHandler = npcHandler, text = "My name is Ned. Ned Nobel. Maybe you knew my father, his name was Alfred!" })
keywordHandler:addKeyword({ "alfred" }, StdModule.say, { npcHandler = npcHandler, text = "He laid the foundation for my invention." })
keywordHandler:addKeyword({ "father" }, StdModule.say, { npcHandler = npcHandler, text = "He laid the foundation for my invention." })
keywordHandler:addKeyword({ "invention" }, StdModule.say, { npcHandler = npcHandler, text = "I did plenty of testing and I can proudly say that they are much safer and better now. Nevertheless I can't tell you the formula. It's a {secret}." })
keywordHandler:addKeyword({ "job" }, StdModule.say, { npcHandler = npcHandler, text = "I'm an inventor and a salesman. You know, without money no inventions." })

local function creatureSayCallback(npc, creature, type, message)
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if MsgContains(message, "secret") then
		return endTalk(npc, creature)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Hi fellow, do you need rockits for the upcoming turn of the year? Just let me know if you want to {trade}.")
npcHandler:setMessage(MESSAGE_SENDTRADE, "Here, take a look. But don't light them here in my pocket! I wish you a Happy New Year!")
npcHandler:setMessage(MESSAGE_FAREWELL, "I wish you a prosperous new year |PLAYERNAME|!")
npcHandler:setMessage(MESSAGE_WALKAWAY, "I wish you a prosperous new year |PLAYERNAME|!")
npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

npcType:register(npcConfig)
