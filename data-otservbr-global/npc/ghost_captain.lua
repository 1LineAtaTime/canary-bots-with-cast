-- The Ghost Captain (A Pirate's Death to Me). Spawned only while the event runs by
-- data-otservbr-global/scripts/annual_events/pirates_death/pirates_death.lua: in his cave under Calcanea (Ghost Captain:
-- 125.169,126.49,8 = 32169,32305,8) and in the cabin of his ship (125.214,126.56,11 = 32214,32312,11).
-- Lines: the official Ghost Captain dialogue (hi, help, procedure, opportunity, job, ghost, ship, name, hull, soul core,
-- spirit flame). The look: Looks like a Pirate Ghost (196).
local internalNpcName = "Ghost Captain"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 196,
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

npcConfig.voices = {
	interval = 15000,
	chance = 20,
	{ text = "One day I will be free!" },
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

local function say(keywords, text)
	keywordHandler:addKeyword(keywords, StdModule.say, { npcHandler = npcHandler, text = text })
end

say({ "help" }, "Read the manuals that should be lying around here. Some of my former helpers wrote all that stuff down to assist those who might come after them. ... It is IMPORTANT that you understand the {procedure}. As soon as we embark on our journey, we will have only a few moments to get to the battle stations until the trouble begins. ... It's not easy to sail through the netherworld, so don't make it harder by missing vital facts.")
say({ "procedure" }, "You have to man all stations. Each station must be attended by one person. Read the manual over there, it will help you significantly. ... You'll have to act swiftly and correctly, else we'll lose our chance to chart the waters of the nether. If you fail on your duties on the ship, we have lost this {opportunity}, too.")
say({ "opportunity" }, "If we fail, I will have to gather new strength and we have to try it anew after a while.")
say({ "job" }, "What do you think? I'm dead and forgotten. I'm just a shadow of the man I used to be. I'm a {ghost} now.")
say({ "ghost" }, "Just like me, my ship is not from this world anymore. We belong to another world now and it's hard to pass into the world of the living. ... I can twist myself through the barrier sometimes but to get my ship through it requires more power than I've got available. For this reason we needed the power of the spectral scum you caught earlier. ... This way we do not only put those lost souls to rest, but also gather the energy that is needed to get the ship through the barrier of worlds. With my ship here, we might be able to reach the Mourning Isles.")
say({ "ship" }, "Over the centuries, my ship has become more of an entity than an ordinary ghost ship. ... It's been my only ally throughout the ages, well almost. We've been through a lot of tough things and I want you to treat my ship with respect. ... The most living parts of the ship, save for the {hull} itself, are the {soul core} and the {spirit flame}. ... You can reach the ship by using the mechanism in the south. Four of you have to stand on the plates when one of you pulls the lever. All of you have to be aligned to the same spirit mark though.")
say({ "name" }, "I've lost my name along with the chance to pass into the afterlife. One day I may have a name again, but only to be mourned since I will finally rest in peace then.")
say({ "hull" }, "The hull is made by spectral wood and can easily stand the spirit storms of the netherworld. Still, it is a great danger that the wood is satiated so much with spirit energy that is becomes a feast for those damn ghost rats. ... Gladly we still have some good old ghost dusters in the ship, they'll teach them a lesson. Still, these rats can do considerable damage to the hull if no one takes care of them.")
say({ "soul core" }, "It's hard to describe what it is exactly. I'd call it the ship's heart and soul. ... You can literally see the ship's health and well-being by inspecting the core. If the core is damaged, it is a really baaaad thing, you know!? ... The good thing is that soul sparks, which are quite common in these parts of the netherworld, emit a strengthening aura that can fix any damage of the core. ... They have to be led to the core though since they are only attracted by living creatures.")
say({ "spirit flame" }, "The flame is what keeps the ship moving. Elements are not common here in the netherworld and are a powerful source of energy. ... The spirit flame charges itself on energy of certain elements. These elements have to be distributed to the corresponding shrines. ... When a shrine obtains the correct energy charge, it fuels the spiritual force of the ship and reinvigorates the spirit flame in return. ... If this delicate balance were ever to break, we would lose our energy source and couldn't continue our travel through the netherworld or even strand here.")

npcHandler:setMessage(MESSAGE_GREET, "Greetings |PLAYERNAME|! Are you ready to {help} me?")
npcHandler:setMessage(MESSAGE_FAREWELL, "One day I will be free!")
npcHandler:setMessage(MESSAGE_WALKAWAY, "One day I will be free!")

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

npcType:register(npcConfig)
