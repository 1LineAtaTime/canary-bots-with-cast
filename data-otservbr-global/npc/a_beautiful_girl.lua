-- A Beautiful Girl: Devovorga's soul in a human body, in her lair under Vengoth (Rise of Devovorga,
-- ). Spawned only during the event's first stage by
-- data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua; talking to her wakes Devovorga (Devovorga.onGirlGreet counts the
-- conversations). Dialogue: the official A Beautiful Girl dialogue.
local internalNpcName = "A Beautiful Girl"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 2000
npcConfig.walkRadius = 2

npcConfig.outfit = {
	lookType = 140,
	lookHead = 77,
	lookBody = 81,
	lookLegs = 79,
	lookFeet = 95,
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

say({ "job" }, "I don't have a profane 'job' - it is my destiny to devour evil and bring a new dawn.")
say({ "help" }, "You sound like you wish to help me. Yet I must walk this path alone - but thank you.")
say({ "mission" }, "You sound like you wish to help me. Yet I must walk this path alone - but thank you.")
say({ "quest" }, "You sound like you wish to help me. Yet I must walk this path alone - but thank you.")
say({ "world" }, "I see how corrupt this world has become and it makes me want to cry.")
say({ "tibia" }, "I see how corrupt this world has become and it makes me want to cry.")
say({ "name" }, "My name would be unspeakable for your tongue. You may call me Devovorga - which comes rather close.")
say({ "corrupt" }, "What you call 'corruption' could be salvation - and what you consider 'good' is rotten to its pitch black close.")
say({ "human" }, "You're welcome to join me in the pain you also helped causing.")
say({ "creators" }, "Yes, I was created. And I'm not a mere being like humans, devils, demons or even gods. I'm a weapon. I'm devouring. I'm hungry. I want revenge.")
say({ "devovorga" }, "How cute and shallow that sounds from your limited vocal chords and lips. You should have heard my enslavers pronounce it - accompanied by thunder in their voices that shook earth and sky.")
say({ "trapped" }, "I'm trapped in this useless body. But I can feel it begin to change... finally...")
say({ "vengoth" }, "I've been waiting here for a long time. Even before this continent started turning dark.")
say({ "weapon" }, "I will not turn against you if you just leave me alone and let me do what I have to do - for now.")
say({ "revenge" }, "Can you imagine thousands of years trapped down here? I'm thirsting for life. I will face my creators and enslavers free this beautiful world from them and from anything else that keeps destroying it.")
say({ "enslavers" }, "My enslavers and creators formed and summoned my soul and then, seeing I was too powerful for them, trapping me deep down here. How foolish of them.")

npcHandler:setMessage(MESSAGE_GREET, "So you have come, |PLAYERNAME|. I hoped you would not...")

-- every greeting may count towards her awakening (data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua)
npcHandler:setCallback(CALLBACK_GREET, function(npc, creature)
	local player = Player(creature)
	if player and Devovorga and Devovorga.onGirlGreet then
		Devovorga.onGirlGreet(npc, player)
	end
	return true
end)

-- the transcript's "random message, can be reply to any keyword"
npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, function(npc, creature, type, message)
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if math.random(1, 100) <= 20 then
		npcHandler:say("*shudders and trembles*... wait.. what did you say? I'm trying to focus on our insigni.. no, I mean, interesting conversation, but I feel slightly sick... I'm sorry.", npc, creature)
	end
	return true
end)

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

-- npcType registering the npcConfig table
npcType:register(npcConfig)
