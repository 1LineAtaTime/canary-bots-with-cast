-- Masquerade Days ("masquerade" in data/json/eventscheduler/events.json): Stan sells costume bags in Venore.
local POSITION = Position(32944, 32110, 6)
local npcId

local function placeNpc()
	if npcId and Npc(npcId) then
		return
	end
	local npc = Game.createNpc("Stan", POSITION, false, true)
	if npc then
		npc:setMasterPos(POSITION)
		npcId = npc:getId()
	end
end

local function removeNpc()
	local npc = npcId and Npc(npcId)
	if npc then
		npc:remove()
	end
	npcId = nil
end

-- /event start|stop masquerade places or removes Stan at once
EventCommands.masquerade = {
	start = placeNpc,
	stop = removeNpc,
}

local masqueradeStartup = GlobalEvent("MasqueradeStartup")
function masqueradeStartup.onStartup()
	if EventsScheduler.isActive("masquerade") then
		placeNpc()
		logger.info("[World Change] Masquerade Days are active (Stan in Venore).")
	end
	return true
end
masqueradeStartup:register()
