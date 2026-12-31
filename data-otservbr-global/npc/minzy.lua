-- Minzy, the swamp witch at the cauldron (Bewitched). Spawned only during the
-- event by data-otservbr-global/scripts/annual_events/bewitched/bewitched.lua (32743,31971,12, official coordinates).
-- Dialogue: Minzy transcript (copy in .work/research/bewitched/Minzy.txt). Favour, the
-- potion trade, the ravens and the brew state are answered by Bewitched.npcTalk; the witch look is
-- our pick (the official data gives no outfit).
local internalNpcName = "Minzy"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 0
npcConfig.walkRadius = 0

npcConfig.outfit = {
	lookType = 54,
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

keywordHandler:addKeyword({ "name" }, StdModule.say, { npcHandler = npcHandler, text = "I am known as Minzy." })
keywordHandler:addKeyword({ "job" }, StdModule.say, { npcHandler = npcHandler, text = "I've never considered to follow a profession. But people tend to call me a swamp witch because I sometimes make brews with unusual ingredients in my cauldron. So I guess that is what I am." })
keywordHandler:addKeyword({ "showing up" }, StdModule.say, { npcHandler = npcHandler, text = "I've never considered to follow a profession. But people tend to call me a swamp witch because I sometimes make brews with unusual ingredients in my cauldron. So I guess that is what I am." })
keywordHandler:addKeyword(
	{ "witch" },
	StdModule.say,
	{ npcHandler = npcHandler, text = {
		"Not all witches are evil. Neither do all of us fit into such simple categories like good and evil at all. ...",
		"In these days, several of us work for a common cause and put our differences aside for a greater goal. ...",
		"I think there is a lot to learn from this and I hope it will somehow be an inspiration for others.",
	} }
)
keywordHandler:addKeyword({ "cauldron" }, StdModule.say, { npcHandler = npcHandler, text = "The cauldron is ancient and sacred to us. It bears powerful enchantments and years of use in rituals have changed its very structure in the fabric of reality." })
keywordHandler:addKeyword(
	{ "bane bringer" },
	StdModule.say,
	{
		npcHandler = npcHandler,
		text = {
			"We have to hold the ritual in these days when they are strongest. They might even manifest now and then harass us in our ritual with the help of rotten dead things . ...",
			"But this is nothing compared to their wrath if we should fail the ritual. We would have to wait a whole year to try a new ritual and had to endure the malignant attacks of the bane bringers in the meantime.",
		},
	}
)
keywordHandler:addKeyword(
	{ "attacks" },
	StdModule.say,
	{ npcHandler = npcHandler, text = {
		"The bane bringers work in a very subtle way. You might lose connection to a dear friend, have considerable streaks of bad luck or make new enemies. ...",
		"Perhaps they'd let something of your possession vanish or make you look like a cheater or liar through some strange coincidence. The worst thing they do is eating away your luck and happiness though.",
	} }
)
keywordHandler:addKeyword(
	{ "venore" },
	StdModule.say,
	{ npcHandler = npcHandler, text = {
		"One would guess the trade barons could easily spare the ingredients for the brew, but they won't lift a finger and call us superstitious fools. ...",
		"In the past, they even sent mercenaries to disrupt our ritual but our resistance proved too expensive for their tastes. Still, we failed to complete the ritual that year and many suffered.",
	} }
)
keywordHandler:addKeyword({ "magic" }, StdModule.say, { npcHandler = npcHandler, text = "I won't share my knowledge with strangers. Besides, there is little I know that would be of any practical use at all for you." })
keywordHandler:addKeyword({ "ferumbras" }, StdModule.say, { npcHandler = npcHandler, text = {
	"He has stolen much of his knowledge from several sources. The community of witches suffered particularly from his greed. ...",
	"We will not forget this. Although, some misguided souls sell themselves to him for some of the stolen and now lost knowledge in return.",
} })
keywordHandler:addKeyword({ "excalibug" }, StdModule.say, { npcHandler = npcHandler, text = "Weapons, weapons. Is this all you people care about? The bane bringer threat is a far more imminent event. This should be our focus." })
keywordHandler:addKeyword({ "ingredients" }, StdModule.say, { npcHandler = npcHandler, text = {
	"We need the ingredients and we need many of them. We gather supplies the whole year and prepare most of the brew in advance. ...",
	"But with our numbers dwindling, we need more and more help of the Tibians to save the world. You might gain our favour by helping us in our mission.",
} })

local function creatureSayCallback(npc, creature, type, message)
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if Bewitched then
		Bewitched.npcTalk(npc, Player(creature), message, npcHandler)
	end
	return true
end

npcHandler:setMessage(MESSAGE_GREET, "Welcome. Good you're showing up.")
npcHandler:setMessage(MESSAGE_FAREWELL, "Take care my friend.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Please hurry.")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)


npcType:register(npcConfig)
