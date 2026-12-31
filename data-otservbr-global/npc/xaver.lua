-- Xaver, the friendly orger of Orcsoberfest Island (Orcsoberfest). Spawned only
-- inside the window, from the island overlay's npc file
-- (data-otservbr-global/world/annual_events/orcsoberfest/island-npc.xml; the official data 33776,31075,7, which is
-- 33830,31082,7 on Canary's island, behind his stall's counter).
-- Xaver / Festive Point / Xaver: he sells worms for 1 gold
-- ("worms") and trades furniture, treats, lots and gingerbread hearts for festive points; the
-- festive-point trade is Orcsoberfest.npcTalk (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_prizes.lua).
-- The look is the orger's (o amigável Orger do local, Xaver). Greeting, name,
-- job and farewell lines: OWN WORDING (no transcript is published).
local internalNpcName = "Xaver"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 1255,
	lookHead = 79,
	lookBody = 6,
	lookLegs = 94,
	lookFeet = 2,
}

npcConfig.flags = {
	floorchange = false,
	profession = "trader",
}
npcConfig.speechBubble = SPEECHBUBBLE_TRADE

npcConfig.voices = {
	interval = 15000,
	chance = 30,
	{ text = "Festive points for festive prizes! Come and have a look!" },
	{ text = "Worms! Fresh worms for the bass fishing!" },
}

npcConfig.shop = {
	{ itemName = "worm", clientId = 3492, buy = 1 },
}

npcType.onBuyItem = function(npc, player, itemId, subType, amount, ignore, inBackpacks, totalCost)
	npc:sellItem(player, itemId, amount, subType, 0, ignore, inBackpacks)
end
npcType.onSellItem = function(npc, player, itemId, subtype, amount, ignore, name, totalCost) end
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

keywordHandler:addKeyword({ "name" }, StdModule.say, { npcHandler = npcHandler, text = "Xaver. Everybody on this island knows Xaver!" })
keywordHandler:addKeyword({ "job" }, StdModule.say, { npcHandler = npcHandler, text = "I keep the prizes of the Orcsoberfest. Win the games, earn festive points and spend them here. I also have {worms} for the bass fishing." })
keywordHandler:addKeyword({ "orcsoberfest" }, StdModule.say, { npcHandler = npcHandler, text = "Food, beer and games! The orgers celebrate twice a year and the orcs make sure no plate and no mug is ever empty." })

local function creatureSayCallback(npc, creature, type, message)
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	local player = Player(creature)
	local msg = message:lower()
	if msg:find("worm", 1, true) then
		npc:openShopWindow(player)
		if Orcsoberfest and Orcsoberfest.npcSay then
			Orcsoberfest.npcSay(npc, player, "Worms for the bass fishing, one gold each.", npcHandler)
		else
			npcHandler:say("Worms for the bass fishing, one gold each.", npc, creature)
		end
		return true
	end
	if Orcsoberfest and Orcsoberfest.npcTalk then
		return Orcsoberfest.npcTalk(npc, player, message, npcHandler)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Welcome to the Orcsoberfest, |PLAYERNAME|! Ask me about {festive points}, {furniture}, {treats}, {gingerbread hearts} and {lots}, or buy some {worms}.")
npcHandler:setMessage(MESSAGE_FAREWELL, "Enjoy the festival!")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Enjoy the festival!")
npcHandler:setMessage(MESSAGE_SENDTRADE, "Worms for the bass fishing, one gold each.")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
