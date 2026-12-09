local firstRaid = MoveEvent()
local secondRaid = MoveEvent()
local thirdRaid = MoveEvent()

local spawnMonsterName = "Brachiodemon"

-- Bots pass each raid without surviving it (owner rule, like the #475 access gates). A player gets past
-- a raid room only through the zone kick when the raid ends (soul_war.lua: setRemoveDestination(exitPosition)).
-- A bot stepping on its raid's passage tile is put on that same exit. Mirrored in tools/botnavsim/step_tp.py.
local botPassagePositions = {
	[1] = Position(34000, 31077, 9),
	[2] = Position(34019, 31039, 10),
	[3] = Position(34027, 31075, 11),
}

-- Registering encounters, stages and move events
for raidNumber, raid in ipairs(SoulWarQuest.claustrophobicInfernoRaids) do
	-- Registering encounter
	local raidName = string.format("Claustrophobic Inferno Raid %d", raidNumber)
	local encounter = Encounter(raidName, {
		zone = raid.getZone(),
		timeToSpawnMonsters = "3s",
	})

	local spawnTimes = SoulWarQuest.claustrophobicInfernoRaids.suriviveTime / SoulWarQuest.claustrophobicInfernoRaids.spawnTime

	-- Registering encounter stages
	for i = 1, spawnTimes do
		encounter
			:addSpawnMonsters({
				{
					name = spawnMonsterName,
					positions = raid.spawns,
				},
			})
			:autoAdvance(SoulWarQuest.claustrophobicInfernoRaids.spawnTime * 1000)
	end

	function encounter:onReset(position)
		encounter:removeMonsters()
		addEvent(function(zone)
			zone:refresh()
			zone:removePlayers()
		end, SoulWarQuest.claustrophobicInfernoRaids.timeToKick * 1000, raid.getZone())
		logger.debug("{} has ended", raidName)
	end

	encounter:register()

	-- Registering move event
	local raidMoveEvent = MoveEvent()

	function raidMoveEvent.onStepIn(creature, item, position, fromPosition)
		if not creature:getPlayer() then
			return true
		end
		if fromPosition.y == position.y - (raidNumber % 2 ~= 0 and -1 or 1) then -- if player comes from the raid zone don't start the raid
			return
		end
		logger.debug("{} has started", raidName)
		encounter:start()
		return true
	end

	for _, pos in pairs(raid.sandTimerPositions) do
		raidMoveEvent:position(pos)
	end

	raidMoveEvent:register()

	local botPassage = MoveEvent()

	function botPassage.onStepIn(creature, item, position, fromPosition)
		local player = creature:getPlayer()
		if not player or not player:isBotPlayer() then
			return true
		end
		local exit = Position(raid.exitPosition)
		player:teleportTo(exit)
		exit:sendMagicEffect(CONST_ME_TELEPORT)
		logger.info("[SOULWAR_BYPASS] bot={} raid={} to=({},{},{})", player:getName(), raidNumber, exit.x, exit.y, exit.z)
		return true
	end

	botPassage:position(botPassagePositions[raidNumber])
	botPassage:register()
end
