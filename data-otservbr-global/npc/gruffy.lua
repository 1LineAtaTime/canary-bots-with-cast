-- Gruffy (Annual Autumn Vintage). Spawned only during the event by
-- data-otservbr-global/scripts/annual_events/autumn_vintage/autumn_vintage.lua, in the Winterberry cellar (32569,31566,8).
-- Dialogue: the official Annual Autumn Vintage quest details transcripts and the s2ward/tibia NPC text dump
-- (data/npcs/text/Various/Gruffy.txt); sounds: Gruffy. The outfit is our pick.
local internalNpcName = "Gruffy"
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
	lookHead = 78,
	lookBody = 87,
	lookLegs = 94,
	lookFeet = 114,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "Man, I wish I could join you treading, this must be the most boring job in all Tibia." },
	{ text = "Proper treading is essential for proper juice." },
	{ text = "Hey what are you doing there - leave that barrel alone!" },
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

local SOCIETY = {
	"The Combined Magical Winterberry Society was founded more than one hundred years ago by mage Tolwyn Winter. ...",
	"It is our duty to ensure the harvesting and processing of winterberries to secure a steady flow of the appropriate magical resources for potions and other magical fluids in this world. ...",
}
local BERRIES = {
	"Winterberries are special berries only harvestable during a short time of the year. They are used to refine potions of all sorts. They can severely enhance their magical effects. ...",
	"Without them it is generally a little more difficult to create effective potions.",
}
local AUTUMN = "The Annual Autumn Vintage is our chance to gather the rare and valuable winterberries. Our job is it to oversee the gathering and especially the treading of the berries which then will be used to refine all sorts of magical potions."
local POTIONS = "We oversee the treading of winterberries in all of Tibia. The processed berries will be used to refine magical potions such as health or mana potions."

local TOPIC_MISSION, TOPIC_LEAVE = 1, 2

local MISSION = {
	"Alright, first thing is - you deliver your berries and put them into one of the moulds over there. We need to fill the vat with berries before the actual treading can start. ...",
	"When enough winterberries have been put into the moulds, the vat is full and the treading starts. When this time has come, everyone needs to enter the vat and start TREADING like they never trod before. ...",
	"It's possible that you may have to deal with the berry pest, a whole swarm of small flying buggers who will try to feed on the winterberries. ...",
	"If that happens, you will have to remove them. All of them, or the treading cannot continue. ...",
	"Depending on the state of the berries, you will need to add water or sugar to the mix after some time. I will tell you which, just listen to me when the time comes. ...",
	"Whenever you want to return to Thais, simply ask me to {transport} you back. And that's basically it. All clear or do you want me to repeat it?",
}

local function creatureSayCallback(npc, creature, type, message)
	local player = Player(creature)
	local playerId = player:getId()
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	local topic = npcHandler:getTopic(playerId)
	if topic == TOPIC_LEAVE then
		npcHandler:setTopic(playerId, 0)
		if MsgContains(message, "yes") and AutumnVintage then
			npcHandler:removeInteraction(npc, creature)
			AutumnVintage.toThais(player)
		else
			npcHandler:say("Well, just ask me again if you really want to leave.", npc, creature)
		end
		return true
	elseif topic == TOPIC_MISSION then
		npcHandler:setTopic(playerId, 0)
		if MsgContains(message, "repeat") or MsgContains(message, "yes") then
			local again = { (unpack or table.unpack)(MISSION) }
			again[1] = "Alright, then here we go again. - you deliver your berries and put them into one of the moulds over there. We need to fill the vat with berries before the actual treading can start. ..."
			npcHandler:say(again, npc, creature)
			npcHandler:setTopic(playerId, TOPIC_MISSION)
		else
			npcHandler:say("There you go, happy treading!", npc, creature)
		end
		return true
	end
	if MsgContains(message, "mission") then
		npcHandler:say(MISSION, npc, creature)
		npcHandler:setTopic(playerId, TOPIC_MISSION)
	elseif MsgContains(message, "transport") or MsgContains(message, "thais") then
		npcHandler:say("Alright, so you want to return to Thais. Are you ready to leave?", npc, creature)
		npcHandler:setTopic(playerId, TOPIC_LEAVE)
	elseif MsgContains(message, "status") then
		npcHandler:say(AutumnVintage and AutumnVintage.statusText() or "...", npc, creature)
	elseif MsgContains(message, "society") or MsgContains(message, "combined") then
		npcHandler:say({ SOCIETY[1], SOCIETY[2], "What? No, all further information is on a... a 'need to know' basis. Where? No! That's not - I mean I won't tell you where our... IF we even HAVE any headquarters." }, npc, creature)
	elseif MsgContains(message, "name") then
		npcHandler:say({
			"Name's Gruffy, I'm a proud *sigh* representative of the... etcetera, etcetera... Combiwintersociety etcetera. You get the idea. ...",
			"As you probably already know, we have a {mission} for you - and, based on your presence here, I assume you recently accepted to help us.",
		}, npc, creature)
	elseif MsgContains(message, "job") or MsgContains(message, "good") then
		npcHandler:say("The Combined Magical Winterberry Society and its members try to ensure the harvesting and processing of winterberries to all sorts of useful, magical fluids.", npc, creature)
	elseif MsgContains(message, "news") then
		npcHandler:say("Well it's the Annual Autumn Vintage. We should try to gather and process as much winterberries as possible this year.", npc, creature)
	elseif MsgContains(message, "autumn") then
		npcHandler:say(AUTUMN, npc, creature)
	elseif MsgContains(message, "berries") or MsgContains(message, "winterberry") or MsgContains(message, "winterberries") then
		npcHandler:say(BERRIES, npc, creature)
	elseif MsgContains(message, "potion") then
		npcHandler:say(POTIONS, npc, creature)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Hello there |PLAYERNAME|! It's {good} to see you.")
npcHandler:setMessage(MESSAGE_FAREWELL, "See you around.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Ok no goodbye then, fine with me.")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
