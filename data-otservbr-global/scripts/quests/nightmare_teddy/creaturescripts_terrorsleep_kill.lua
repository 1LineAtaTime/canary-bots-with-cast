-- Nightmare Teddy Quest.
-- the official Nightmare Teddy Quest quest details: on the Nightmare Isles islet that holds the only Terrorsleeps
-- is a chest of drawers "which can only be opened by players who have taken part in killing all six
-- Terrorsleeps"; a community Q&A (2019): "x6 Terrorsleep" in the last room. Every player on a Terrorsleep's
-- damage map, when it dies on the islet, counts one kill (questKV "NightmareTeddyQuest" / "terrorsleeps").
-- The other Terrorsleeps (Roshamuul, Feyrist) do not count.

local ISLET = { fromX = 33435, toX = 33465, fromY = 32595, toY = 32625, z = 11 }
local NEEDED = 6

local function onIslet(pos)
	return pos.z == ISLET.z and pos.x >= ISLET.fromX and pos.x <= ISLET.toX and pos.y >= ISLET.fromY and pos.y <= ISLET.toY
end

-- The chest (uid 6306) asks this before it gives the reward: see lib/core/world_quest_reward.lua.
QuestRewardConditions = QuestRewardConditions or {}
QuestRewardConditions["NightmareTeddyQuest"] = function(player)
	local kills = player:questKV("NightmareTeddyQuest"):get("terrorsleeps") or 0
	-- No official text is known for the refusal; this one only says what is missing.
	return kills >= NEEDED, string.format("The drawers will not open. Only those who took part in killing all six Terrorsleeps may open them (%d/%d).", kills, NEEDED)
end

local terrorsleepKill = CreatureEvent("NightmareTeddyTerrorsleepKill")

function terrorsleepKill.onDeath(creature, corpse, killer, mostDamageKiller, lastHitUnjustified, mostDamageUnjustified)
	local monster = creature and creature:getMonster()
	if not monster or not onIslet(monster:getPosition()) then
		return true
	end
	for creatureId, _ in pairs(monster:getDamageMap()) do
		local player = Player(creatureId)
		if player then
			local kv = player:questKV("NightmareTeddyQuest")
			if not kv:get("completed") then
				local kills = (kv:get("terrorsleeps") or 0) + 1
				kv:set("terrorsleeps", kills)
				if kills == NEEDED then
					player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You took part in killing all six Terrorsleeps. The chest of drawers on this islet will open for you now.")
				end
			end
		end
	end
	return true
end

terrorsleepKill:register()

local terrorsleepStartup = GlobalEvent("NightmareTeddyStartup")

function terrorsleepStartup.onStartup()
	local mType = MonsterType("Terrorsleep")
	if not mType then
		logger.error("[NightmareTeddy] monster type Terrorsleep not found: the Nightmare Teddy chest cannot be earned")
		return true
	end
	mType:registerEvent("NightmareTeddyTerrorsleepKill")
	return true
end

terrorsleepStartup:register()
