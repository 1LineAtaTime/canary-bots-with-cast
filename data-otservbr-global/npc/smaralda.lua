-- Smaralda, the clairvoyant (A Pirate's Death to Me). Spawned only while the event runs by
-- data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua, south of the Thais lighthouse (Smaralda:
-- 125.235,126.39,7 = 32235,32295,7).
-- Lines: the official Smaralda dialogue and s2ward/tibia data/npcs/text/Thais/Smaralda.txt (hi, name, job, old stories,
-- fate, fortuneteller, pirate, ship, mourning isles, curse, spirit, soul seeing, join, trade, journeys, bye).
-- OWN DEFAULT: the look (an old fortuneteller in a mage's robe). PiratesDeath.smaralda* decide the soul mark, the scum
-- bag and the crew; "trade" sells a new scum bag for 500 gp (Scum Bag: buy from Smaralda, 500).
local internalNpcName = "Smaralda"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 138,
	lookHead = 0,
	lookBody = 94,
	lookLegs = 94,
	lookFeet = 114,
	lookAddons = 0,
}

npcConfig.flags = {
	floorchange = false,
	profession = "trader",
}
npcConfig.speechBubble = SPEECHBUBBLE_TRADE

npcConfig.voices = {
	interval = 15000,
	chance = 20,
	{ text = "I can feel the wind of fate!" },
}

npcConfig.shop = {
	{ itemName = "scum bag", clientId = 12237, buy = 500 },
}

npcType.onBuyItem = function(npc, player, itemId, subType, amount, ignore, inBackpacks, totalCost)
	if PiratesDeath and PiratesDeath.staysOut and PiratesDeath.staysOut(player) then
		return
	end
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

local function say(keywords, text)
	keywordHandler:addKeyword(keywords, StdModule.say, { npcHandler = npcHandler, text = text })
end

say({ "name" }, "I am only known as Smaralda in these days.")
say({ "job" }, "My endeavours of the past are unimportant. I'm nothing but an old woman that sometimes dabbles with the mystic arts. ... Now I'm just a fortuneteller and sometimes a helper of fate. And I know a few old stories.")
say({ "old stories" }, "Of all stories that I could tell, there is only one that is of importance in these days. This is the story about the old {pirate}.")
say({ "fate" }, "Fate is a road that we all travel but rarely notice. Long ago I have bound my fate to that of a pirate whose name can't be spoken anymore. ... I try to ease his gruesome fate with my abilities.")
say({ "fortuneteller" }, "I rarely use my gift in these days. I use it only to help the old pirate to find the rest that he deserves by finding a crew for his {ship}.")
say({ "pirate" }, "The good old captain was never one of the evil bandits of the seas but a gentleman robber who actually fought for freedom and against slavery. ... Of all the things, good or bad he did in his life, the most fateful was a promise he made to his people to bring back a holy icon that other pirates had robbed while he was away. ... He tracked the icon to the {Mourning Isles} but there he met his cruel fate and died without fulfilling his promise.")
say({ "ship" }, "No ordinary ship can hope to reach the legendary Mourning Isles. But there is one ship that could do it! It is the ship of the old pirate. ... In these days he is looking for a crew of mortals to help him end his self-imposed {curse}.")
say({ "mourning isles" }, "These isles seemed to be cursed by the gods even before the first living beings arrived there. Since then they've had a history of pain, treachery and desolation. But the lure of its treasures is still strong. ... Many would try to brave the undead inhabitants of the isles to rob them of their treasure but there is no ship of the living that can still reach the isles.")
say({ "curse" }, "The old pirate made a promise to return an icon from the Mourning Isles. A promise he could not fulfil. ... Again and again he is looking for helpers that will allow him to summon his ship to this world and reach these cursed isles to finally find that icon. ... You might be able to help him, but only after my {soul seeing} reveals which spirit mark will govern your life for the next cycle. ... Even then you will have to find three others with the same spirit mark bound to them to provide the pirate with a strong and capable crew.")
say({ "spirit" }, "There are spirits all around us. Some are close to the world of the living, some are far away. Some of them sympathize with our trials and sense some kind of familiarity to us. ... These spirits attach themselves to us for a period of time when they feel that our fate corresponds with certain aspects of their own. I learned how to visualise those spirits and therefore can say a bit about the future that might await you. ... Even more, I connected those spirits to a certain symbolism to make the concept more accessible. I learned that people that share the same symbols are somehow connected by fate. ... We can use this fact to help the captain to find his crew. He needs people who are connected to each other to help him in his quest.")

-- topic per player: 1 soul seeing asked, 2 soul seeing confirmed once, 3 join offered
local topic = {}

local function talk(npc, creature, fn)
	local player = Player(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if not PiratesDeath then
		npcHandler:say("The spirits are silent today.", npc, creature)
		return true
	end
	fn(player)
	return true
end

keywordHandler:addKeyword({ "soul seeing" }, function(npc, creature)
	return talk(npc, creature, function(player)
		local text, ask = PiratesDeath.smaraldaSoulSeeing(npc, player)
		topic[player:getId()] = ask and 1 or nil
		npcHandler:say(text, npc, creature)
	end)
end)

keywordHandler:addKeyword({ "join" }, function(npc, creature)
	return talk(npc, creature, function(player)
		local text, ask = PiratesDeath.smaraldaJoin(npc, player)
		topic[player:getId()] = ask and 3 or nil
		npcHandler:say(text, npc, creature)
	end)
end)

keywordHandler:addKeyword({ "journeys" }, function(npc, creature)
	return talk(npc, creature, function(player)
		npcHandler:say(PiratesDeath.smaraldaJourneys(), npc, creature)
	end)
end)

keywordHandler:addKeyword({ "successful journeys" }, function(npc, creature)
	return talk(npc, creature, function(player)
		npcHandler:say(PiratesDeath.smaraldaJourneys(), npc, creature)
	end)
end)

keywordHandler:addKeyword({ "yes" }, function(npc, creature)
	local player = Player(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) or not topic[player:getId()] then
		return false
	end
	local t = topic[player:getId()]
	if t == 1 then
		topic[player:getId()] = 2
		npcHandler:say("So let me have a look into your soul my young friend. Are you sure you are prepared for your fate?", npc, creature)
	elseif t == 2 then
		topic[player:getId()] = nil
		npcHandler:say(PiratesDeath.smaraldaReveal(npc, player), npc, creature)
	elseif t == 3 then
		topic[player:getId()] = nil
		npcHandler:say(PiratesDeath.smaraldaGiveBag(npc, player), npc, creature)
	end
	return true
end)

keywordHandler:addKeyword({ "no" }, function(npc, creature)
	local player = Player(creature)
	if not player or not npcHandler:checkInteraction(npc, creature) or not topic[player:getId()] then
		return false
	end
	topic[player:getId()] = nil
	npcHandler:say("As you wish. Fate will wait for you.", npc, creature)
	return true
end)

npcHandler:setMessage(MESSAGE_GREET, "Welcome |PLAYERNAME|! Let us talk about {fate}.")
npcHandler:setMessage(MESSAGE_FAREWELL, "Good bye, |PLAYERNAME|.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Good bye.")
npcHandler:setMessage(MESSAGE_SENDTRADE, "You should really take better care of the things entrusted to you. Perhaps you will learn your lesson this time.")

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

npcType:register(npcConfig)
