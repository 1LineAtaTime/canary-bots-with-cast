local internalNpcName = "Frosty"
local npcType = Game.createNpcType(internalNpcName)
local npcConfig = {}

npcConfig.name = internalNpcName
npcConfig.description = internalNpcName

npcConfig.health = 100
npcConfig.maxHealth = npcConfig.health
npcConfig.walkInterval = 2000
npcConfig.walkRadius = 2

npcConfig.outfit = {
	lookType = 1159,
}

npcConfig.flags = {
	floorchange = false,
	profession = "normal",
}
npcConfig.speechBubble = SPEECHBUBBLE_NORMAL

local keywordHandler = KeywordHandler:new()
local npcHandler = NpcHandler:new(keywordHandler)
local talkState = {}
local rtnt = {}

npcType.onAppear = function(npc, creature)
	npcHandler:onAppear(npc, creature)
end

npcType.onDisappear = function(npc, creature)
	npcHandler:onDisappear(npc, creature)
end

npcType.onSay = function(npc, creature, type, message)
	npcHandler:onSay(npc, creature, type, message)
end

npcType.onCloseChannel = function(npc, creature)
	npcHandler:onCloseChannel(npc, creature)
end

npcType.onThink = function(npc, interval)
	npcHandler:onThink(npc, interval)
end

-- Winterlight Solstice: after taking part in the Percht Queen fight once, a Percht
-- Skull buys each of the three sleighs; a second participation (in a later Winterlight) lets him
-- upgrade one to its Variant for another skull, a third to the Finished sleigh. Upgrades need a
-- sleigh obtained in an EARLIER Winterlight. Participation years are counted by
-- data-otservbr-global/scripts/annual_events/winterlight/percht_queen.lua (KV scope winterlight-percht).
local SKULL = 30192
local sleighs = {
	["bright percht sleigh"] = { mount = 133, years = 1, storageID = Storage.Percht1 },
	["cold percht sleigh"] = { mount = 132, years = 1, storageID = Storage.Percht2 },
	["dark percht sleigh"] = { mount = 134, years = 1, storageID = Storage.Percht3 },
	["bright percht sleigh variant"] = { mount = 148, years = 2, needs = 133 },
	["cold percht sleigh variant"] = { mount = 147, years = 2, needs = 132 },
	["dark percht sleigh variant"] = { mount = 149, years = 2, needs = 134 },
	["finished bright percht sleigh"] = { mount = 151, years = 3, needs = 148 },
	["finished cold percht sleigh"] = { mount = 150, years = 3, needs = 147 },
	["finished dark percht sleigh"] = { mount = 152, years = 3, needs = 149 },
}
local baseNames = { "bright percht sleigh", "cold percht sleigh", "dark percht sleigh" }

local function perchtKv(player)
	return player:kv():scoped("winterlight-percht")
end

-- the start of the running Winterlight (or the one still in its reward days), else 0
local function currentOcc()
	return PerchtQueen and PerchtQueen.occ and PerchtQueen.occ() or 0
end

local function hasSleigh(player, info)
	return player:hasMount(info.mount) or (info.storageID and player:getStorageValue(info.storageID) ~= -1)
end

-- nil when allowed, else the reason
local function refusal(player, name, info)
	if hasSleigh(player, info) then
		return "You already have this sleigh!"
	end
	local years = perchtKv(player):get("years") or 0
	if years < info.years then
		if info.years == 1 then
			return "First prove yourself against the {percht} queen beneath this island. Then we can talk about sleighs."
		end
		return "You have to face the percht queen in " .. info.years .. " different winters before I can improve that sleigh."
	end
	if info.needs then
		if not player:hasMount(info.needs) then
			return "I can only improve a sleigh you already have."
		end
		local got = perchtKv(player):get("sleigh-" .. info.needs)
		if got and got == currentOcc() then
			return "You got that sleigh only this winter. Come back next winter and I will improve it."
		end
	end
	return nil
end

local function creatureSayCallback(npc, creature, type, message)
	local player = Player(creature)
	local playerId = player:getId()
	local msg = message:lower()

	if sleighs[msg] then
		local why = refusal(player, msg, sleighs[msg])
		if why then
			npcHandler:say(why, npc, creature)
			npcHandler:resetNpc(npc, creature)
			return true
		end
		npcHandler:say("For a " .. msg .. " you will need 1 " .. ItemType(SKULL):getName() .. ". Do you have it with you?", npc, creature)
		rtnt[playerId] = msg
		talkState[playerId] = 1
		return true
	elseif msg == "percht" then
		npcHandler:say("Nasty creatures especially their queen that sits frozzen on her throne beneath this island.", npc, creature)
	elseif MsgContains(message, "yes") and talkState[playerId] == 1 and rtnt[playerId] then
		local name = rtnt[playerId]
		local info = sleighs[name]
		rtnt[playerId], talkState[playerId] = nil, 0
		local why = refusal(player, name, info)
		if why then
			npcHandler:say(why, npc, creature)
		elseif player:getItemCount(SKULL) < 1 or not player:removeItem(SKULL, 1) then
			npcHandler:say("You do not have needed items!", npc, creature)
		else
			player:addMount(info.mount)
			if info.storageID then
				player:setStorageValue(info.storageID, 1)
			end
			perchtKv(player):set("sleigh-" .. info.mount, currentOcc())
			npcHandler:say("Here you are.", npc, creature)
		end
		npcHandler:resetNpc(npc, creature)
		return true
	elseif MsgContains(message, "upgrade") or MsgContains(message, "improve") or MsgContains(message, "variant") or MsgContains(message, "finished") then
		npcHandler:say("In a later winter I can improve a sleigh for another skull: ask me for a {bright percht sleigh variant}, {cold percht sleigh variant} or {dark percht sleigh variant}, and after that for a {finished bright percht sleigh}, {finished cold percht sleigh} or {finished dark percht sleigh}.", npc, creature)
		npcHandler:resetNpc(npc, creature)
		return true
	elseif MsgContains(message, "mount") or MsgContains(message, "mounts") or MsgContains(message, "sleigh") or MsgContains(message, "sleighs") then
		npcHandler:say("I can give you one of the following sleighs: {" .. table.concat(baseNames, "}, {") .. "}. I can also {upgrade} them.", npc, creature)
		rtnt[playerId] = nil
		talkState[playerId] = 0
		npcHandler:resetNpc(npc, creature)
		return true
	elseif MsgContains(message, "help") then
		npcHandler:say("Just tell me which {sleigh} you want to know more about.", npc, creature)
		rtnt[playerId] = nil
		talkState[playerId] = 0
		npcHandler:resetNpc(npc, creature)
		return true
	elseif talkState[playerId] == 1 then
		npcHandler:say("Come back when you get these items.", npc, creature)
		rtnt[playerId] = nil
		talkState[playerId] = 0
		npcHandler:resetNpc(npc, creature)
		return true
	end
	return true
end

keywordHandler:addKeyword({ "carrot" }, StdModule.say, { npcHandler = npcHandler, text = "What about 'no' do you not understand, hrm? You are more annoying than any {percht} around here! Not to mention those bothersome {bunnies} who try to graw away my nose!" })
keywordHandler:addKeyword({ "percht skull" }, StdModule.say, { npcHandler = npcHandler, text = "Well why didn't you say that rightaway, if you give me such a skull I can give you one of my {sleighs}." })
keywordHandler:addKeyword({ "bunnies" }, StdModule.say, { npcHandler = npcHandler, text = "Always trying to eat my nose!" })

npcHandler:setMessage(MESSAGE_GREET, "No, you can't have my nose! If you're in need of a {carrot}, go to the market or just dig up one! Or did you come to bring me a {percht skull}?")

npcHandler:setCallback(CALLBACK_MESSAGE_DEFAULT, creatureSayCallback)
npcHandler:addModule(FocusModule:new(), npcConfig.name, true, true, true)

-- npcType registering the npcConfig table
npcType:register(npcConfig)
