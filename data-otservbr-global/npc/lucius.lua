local internalNpcName = "Lucius"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 2000
npcConfig.walkRadius = 2

npcConfig.outfit = {
	lookType = 325,
	lookHead = 76,
	lookBody = 79,
	lookLegs = 117,
	lookFeet = 114,
	lookAddons = 3,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

-- Lucius (sounds)
npcConfig.voices = {
	interval = 15000,
	chance = 50,
	{ text = "Bring some light to the world in these dark days!" },
	{ text = "It's the time of the year where we all need some light." },
	{ text = "Welcome, welcome! Come closer!" },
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

-- The Lightbearer (data-otservbr-global/scripts/annual_events/lightbearer/lightbearer.lua).
-- Dialog: the official Lucius dialogue. Canary's map has no Temple of Light island, so in Yalahar
-- Lucius says what he says in the temple and hands out the torch himself. In the reward room
-- (Kazordoon, reward days of a won event) he only talks about midnight shards.
local TORCH_ID = 9042
local SPOTS = {
	one = "The first place might be somewhat hard to find... it is on the Formorgar glacier on Svargrond.",
	two = "The second place is in the Plains of Havoc near the Knightwatch Tower.",
	three = "The third place is underneath the taboo area of Port Hope.",
	four = "The fourth place is in the prison underneath Kazordoon.",
	five = "The fifth place is on Ramoa, one of the Forbidden Islands close to Liberty Bay.",
	six = "The sixth place is in the northern ruins of Edron, near the entrance to the demon lair.",
	seven = "The seventh place is deep underneath Drefia, at the top of the pentagram.",
	eight = "The eighth place is in the middle of Hellgate. It can be found close to a necromantic ritual place.",
	nine = "The ninth place is not very dangerous to reach. It is near Ankrahmun, in the tomb that's covered with tar pits.",
	ten = "The tenth place is quite close to here. Go to the area of the magician quarter where the earth is broken up and hellish creatures are crawling to the surface. Go one level down through one of the holes and search for the fire basin in this area.",
}
local MISSION = {
	"This is the time of the year where demons try hardest to break through to our world. I try my best to keep them away by spiritually empowering magical fire basins. ...",
	"However, I cannot be everywhere at the same time, and there are ten {spots} all over Tibia where the layer between our world and the hellish world is especially thin. ...",
	"You need to travel to these places within a day after I gave you a magical torch. I summoned a lightbearer's basin there. You have to use the torch on a basin to power its light. ...",
	"If you look at a basin, you can see how much energy there is still left. As long as all fire basins are burning, no creatures will be able to enter Tibia. However, when only one fire basin turns dark and disappears, powerful demons will be unleashed onto this world. ...",
	"I can give you only one torch which lasts for a day and will then disappear. Also, you can only use your torch ONCE on each basin. Thus you need to work together with your fellow Tibians. ...",
	"I can either give you the torch now - but remember it will only last for a day - or hold onto it for you until your time to be a lightbearer has come. Do you want that torch right now?",
}

local function eventRunning()
	return EventsScheduler.isActive("lightbearer")
end

local function worldFailed()
	local w = kv:scoped("lightbearer"):get("world")
	return type(w) == "table" and tonumber(w.result) == 2
end

local function creatureSayCallback(npc, creature, type, message)
	local player = Player(creature)
	local playerId = player:getId()
	if not npcHandler:checkInteraction(npc, creature) then
		return false
	end
	if not eventRunning() then
		if MsgContains(message, "shard") or MsgContains(message, "midnight") then
			npcHandler:say("Midnight shards are splinters of evil souls. Every one you bring to me is appreciated.", npc, creature)
		else
			npcHandler:say("Please understand if I'm not too talkative right now, I'm still really tired from staying awake through so many nights. You can still trade {midnight shards} if you want to though.", npc, creature)
		end
		return true
	end
	if worldFailed() then
		npcHandler:say("Unfortunately we weren't able to keep the flames burning... I know you did your best and the time will come that the light will need your guidance again. Be prepared.", npc, creature)
		return true
	end
	local word = message:lower()
	if SPOTS[word] then
		npcHandler:say(SPOTS[word], npc, creature)
	elseif MsgContains(message, "spot") then
		npcHandler:say("There are ten of these fire basins all over Tibia. Ask me for any number between {one} and {ten} to learn more about the location where it can be found.", npc, creature)
	elseif MsgContains(message, "mission") or MsgContains(message, "light") then
		npcHandler:say(MISSION, npc, creature)
		npcHandler:setTopic(playerId, 1)
	elseif MsgContains(message, "yes") and npcHandler:getTopic(playerId) == 1 then
		npcHandler:setTopic(playerId, 0)
		if AnnualEvents.hasClaimed(player, "lightbearer", "torch") then
			npcHandler:say("I can give you only one torch. You will have to make do with the one you got.", npc, creature)
			logger.info("[Annual Events] {}", string.format("lightbearer: torch refused player='%s' reason=already_given", player:getName()))
			return true
		end
		local torch = player:addItem(TORCH_ID, 1)
		if not torch then
			npcHandler:say("You have no room for the torch.", npc, creature)
			return true
		end
		AnnualEvents.claim(player, "lightbearer", "torch")
		npcHandler:say({ "Here is your torch, " .. player:getName() .. ". Please try to keep all ten {spots} burning, and remember you can only use your torch ONCE on each spot. ...", "And be careful - evil might send its minions there from time to time to keep you from lighting the basin." }, npc, creature)
		logger.info("[Annual Events] {}", string.format("lightbearer: torch given player='%s' bot=%s", player:getName(), tostring(player:isBotPlayer())))
	elseif MsgContains(message, "no") and npcHandler:getTopic(playerId) == 1 then
		npcHandler:setTopic(playerId, 0)
		npcHandler:say("Then come back when your time to be a lightbearer has come.", npc, creature)
	elseif MsgContains(message, "torch") then
		npcHandler:say("Those magical torches burn for much longer than normal torches. They will also protect you while you carry them. If you are willing to take on this {mission}, let me know.", npc, creature)
	elseif MsgContains(message, "temple") then
		npcHandler:say("The Temple of Light is an important bastion against the forces of evil. I pray that we can hold it.", npc, creature)
	else
		npcHandler:say("I would love to chat about that with you, but right now your {mission} is much more important.", npc, creature)
	end
	return true
end

keywordHandler:addKeyword({ "name" }, StdModule.say, { npcHandler = npcHandler, text = "My name is Lucius." })
keywordHandler:addKeyword({ "job" }, StdModule.say, { npcHandler = npcHandler, text = "Well, I use to call myself a 'lightbearer'. I provide magical {torches} to light fires at places where hellish creatures are trying to enter our world, thus fending them off." })

npcHandler:setMessage(MESSAGE_GREET, "May light be with you, |PLAYERNAME|!")
npcHandler:setMessage(MESSAGE_FAREWELL, "Farewell and safe journeys, |PLAYERNAME|.")
npcHandler:setMessage(MESSAGE_WALKAWAY, "Farewell and safe journeys.")
npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

-- npcType registering the npcConfig table
npcType:register(npcConfig)
