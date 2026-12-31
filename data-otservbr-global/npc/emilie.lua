-- Emilie (Annual Autumn Vintage). Spawned only during the event by
-- data-otservbr-global/scripts/annual_events/autumn_vintage/autumn_vintage.lua, west of the Thais north gate (32358,32183,7).
-- Dialogue: the official Annual Autumn Vintage quest details transcripts and the s2ward/tibia NPC text dump
-- (data/npcs/text/Thais/Emilie.txt); sounds: Emilie. The outfit is our pick.
local internalNpcName = "Emilie"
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
	{ text = "Annual Autumn Vintaaage!" },
	{ text = "It's this time of the year again - help us gathering winterberries!" },
	{ text = "You have a fine taste? You feel in touch with nature? Forget about that and help us gathering winterberries in time for everyone to enjoy!" },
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
	"It's our duty to ensure the harvesting and processing of winterberries to secure a steady flow of the appropriate magical resources for potions and other magical fluids in this world.",
}
local BERRIES = {
	"Winterberries are special berries only harvestable during a short time of the year. They are used to refine potions of all sorts. They can severely enhance their magical effects. ...",
	"Without them it is generally a little more difficult to create effective potions.",
}
local AUTUMN = "The Annual Autumn Vintage is our chance to gather the rare and valuable winterberries. Our job is it to oversee the gathering and especially the treading of the berries which then will be used to refine all sorts of magical potions."
local POTIONS = "We oversee the treading of winterberries in all of Tibia. The processed berries will be used to refine magical potions such as health or mana potions."

local TOPIC_MISSION, TOPIC_LEAVE = 1, 2

local function creatureSayCallback(npc, creature, type, message)
	local player = Player(creature)
	local playerId = player:getId()
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	local topic = npcHandler:getTopic(playerId)
	if topic == TOPIC_MISSION then
		npcHandler:setTopic(playerId, 0)
		if not MsgContains(message, "yes") then
			npcHandler:say("Well, in this case I'm really sorry and would like to advise you to reconsider your position in this matter.", npc, creature)
		elseif not (AutumnVintage and AutumnVintage.canEnter(player)) then
			npcHandler:say("Hmm... I'm sorry but I don't see any berries there. If you don't show me at least 3 berries, I'm unfortunately in no position to let you in.", npc, creature)
		else
			npcHandler:say("Good! Then I'm officially allowed and encouraged to transport you to one of our cellars. Are you prepared to leave?", npc, creature)
			npcHandler:setTopic(playerId, TOPIC_LEAVE)
		end
		return true
	elseif topic == TOPIC_LEAVE then
		npcHandler:setTopic(playerId, 0)
		if MsgContains(message, "yes") and AutumnVintage and AutumnVintage.canEnter(player) then
			npcHandler:say("Just perfect! Have a safe journey! And good treading...", npc, creature)
			npcHandler:removeInteraction(npc, creature)
			AutumnVintage.toCellar(player)
		else
			npcHandler:say("Please return to me as soon as you made up your undecisive mind.", npc, creature)
		end
		return true
	end
	if MsgContains(message, "mission") then
		npcHandler:say({
			"Ahem... WELCOME! The Combined Magical Winterberry Society is proud to have you on board... mumble... mmh... which thank you very much... in our humble opinion... is our duty to... mumble ...",
			"And that is why you are here now. To help us, yourself and everyone around you of course. Are you ready to join us and do you have at least 3 bunches of winterberries with you?",
		}, npc, creature)
		npcHandler:setTopic(playerId, TOPIC_MISSION)
	elseif MsgContains(message, "status") then
		npcHandler:say(AutumnVintage and AutumnVintage.statusText() or "...", npc, creature)
	elseif MsgContains(message, "society") or MsgContains(message, "combined") then
		npcHandler:say(SOCIETY, npc, creature)
	elseif MsgContains(message, "job") or MsgContains(message, "helpful") then
		npcHandler:say({
			"We agents of the Combined Magical Winterberry Society try to ensure the harvesting and processing of winterberries into all sorts of useful, magical fluids. ...",
			"AND we have an important {mission} for you - yes you. One that will influence practically all of Tibia.",
		}, npc, creature)
	elseif MsgContains(message, "name") then
		npcHandler:say("I'm Emilie, proud representative of the Combined Magical Winterberry Society.", npc, creature)
	elseif MsgContains(message, "news") then
		npcHandler:say("It's the Annual Autumn Vintage! What other news can there possibly be!", npc, creature)
	elseif MsgContains(message, "autumn") then
		npcHandler:say(AUTUMN, npc, creature)
	elseif MsgContains(message, "berries") or MsgContains(message, "winterberry") or MsgContains(message, "winterberries") then
		npcHandler:say(BERRIES, npc, creature)
	elseif MsgContains(message, "potion") then
		npcHandler:say(POTIONS, npc, creature)
	elseif MsgContains(message, "king") then
		npcHandler:say("I sure hope he's gathering berries right now.", npc, creature)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Hello {helpful} citizen |PLAYERNAME|! Finally!")
npcHandler:setMessage(MESSAGE_FAREWELL, "Goodbye, I really hope we can do this right in time this year.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Wh... but you didn't even... hmpf!")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
