-- Valentine's Day ("valentine" in data/json/eventscheduler/events.json): Valentina sells cakes, cards, roses and Heart Backpacks in Greenshore.
local POSITION = Position(32271, 32052, 7)
local npcId

local function placeNpc()
	if npcId and Npc(npcId) then
		return
	end
	local npc = Game.createNpc("Valentina", POSITION, false, true)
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

-- /event start|stop valentine places or removes Valentina at once
EventCommands.valentine = {
	start = placeNpc,
	stop = removeNpc,
}

local valentineStartup = GlobalEvent("ValentineStartup")
function valentineStartup.onStartup()
	if EventsScheduler.isActive("valentine") then
		placeNpc()
		logger.info("[World Change] Valentine's Day is active (Valentina in Greenshore).")
	end
	return true
end
valentineStartup:register()
