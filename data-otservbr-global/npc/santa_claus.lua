local internalNpcName = "Santa Claus"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 2000
npcConfig.walkRadius = 2

npcConfig.outfit = {
	lookType = 160,
	lookHead = 0,
	lookBody = 112,
	lookLegs = 93,
	lookFeet = 95,
}

npcConfig.flags = {
	floorchange = false,
	profession = "trader",
}
npcConfig.speechBubble = SPEECHBUBBLE_TRADE

local keywordHandler = KeywordHandler:new()
local npcHandler = NpcHandler:new(keywordHandler)

local talkState = {}
npcType.onAppear = function(npc, creature)
	npcHandler:onAppear(npc, creature)
end

npcType.onDisappear = function(npc, creature)
	npcHandler:onDisappear(npc, creature)
end

npcType.onSay = function(npc, creature, type, message)
	npcHandler:onSay(npc, creature, type, message)
end

npcType.onThink = function(npc, interval)
	npcHandler:onThink(npc, interval)
end

local normalItems = {
	{ 7439, 7440, 7443 },
	{ 3599, 6507 },
	{ 3599, 6508 },
	{ 3599, 6506 },
	{ 3599, 2995 },
	{ 3599, 2992 },
	{ 3051, 3097, 3098 },
	{ 10310 },
	{ 3039 },
	{ 3036 },
}

local semiRareItems = {
	{ 3057 },
	{ 9040 },
	{ 9058 },
	{ 5080 },
}

local rareItems = {
	{ 2991 },
	{ 5919 },
	{ 6567 },
	{ 10338 },
	{ 10339 },
	{ 6566 },
	{ 2993 },
}

local veryRareItems = {
	{ 3570 },
	{ 3001 },
	{ 3553 },
	{ 9604 },
	{ 5804 },
}

local function getReward()
	local rewardTable = {}
	local random = math.random(100)
	-- Rarest first: checking <= 90 first left the other branches unreachable and
	-- an empty table for rolls 91-100 (math.random(0) -> Lua error, no present).
	if random <= 10 then
		rewardTable = veryRareItems
	elseif random <= 30 then
		rewardTable = rareItems
	elseif random <= 70 then
		rewardTable = semiRareItems
	else
		rewardTable = normalItems
	end

	local rewardItem = rewardTable[math.random(#rewardTable)]
	return rewardItem
end

local function creatureSayCallback(npc, creature, type, message)
	local talkUser = NPCHANDLER_CONVBEHAVIOR == CONVERSATION_DEFAULT and 0 or creature

	-- The Lightbearer (data-otservbr-global/scripts/annual_events/lightbearer/lightbearer.lua): a character who lit all ten
	-- basins on a successful world gets the Blazebringer mount (Blazebringer).
	if MsgContains(message, "special") and MsgContains(message, "present") then
		local player = Player(creature)
		if not EventsScheduler.isActive("christmas") then
			npcHandler:say("Come back at Christmas time, my child. Then I will have a present for you.", npc, creature)
		elseif player:hasMount(9) then
			npcHandler:say("You already have your very special present, my child.", npc, creature)
		elseif LIGHTBEARER and LIGHTBEARER.blazebringerEligible and LIGHTBEARER.blazebringerEligible(player) then
			player:addMount(9)
			player:addAchievement("Luminous Kitty")
			npcHandler:say("Ho ho ho! You kept every basin burning this year. Here is your very special present!", npc, creature)
			logger.info("[Lightbearer] Santa gave the Blazebringer to player '{}'", player:getName())
		else
			npcHandler:say("Very special presents are only for those who kept all the basins burning this year, my child.", npc, creature)
		end
		return true
	end

	if MsgContains(message, "present") then
		local player = Player(creature)
		-- One present per character per Christmas, only during it (his home on Vega is permanent):
		-- the player's "christmas" KV keeps the start of the window the present was given in.
		local christmas = EventsScheduler.getEvent("christmas")
		if not (christmas and christmas.active) then
			npcHandler:say("Come back at Christmas time, my child. Then I will have a present for you.", npc, creature)
			return false
		end
		local playerKV = player:kv():scoped("christmas")
		if playerKV:get("present") == christmas.startTime then
			npcHandler:say("You can't get other present.", npc, creature)
			return false
		end

		local reward = getReward()
		local cont = Container(Player(creature):addItem(6510):getUniqueId())
		local count = 1

		for i = 1, #reward do
			if reward[i] == 2992 or reward[i] == 3599 then
				count = 10
			end

			cont:addItem(reward[i], count)
		end

		playerKV:set("present", christmas.startTime)
		npcHandler:say("Merry Christmas!", npc, creature)
	end

	return true
end

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)

npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

-- npcType registering the npcConfig table
npcType:register(npcConfig)
