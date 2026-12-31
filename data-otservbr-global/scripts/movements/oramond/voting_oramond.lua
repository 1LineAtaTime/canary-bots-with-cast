-- Slime slide in the Rathleton Magistrate: leads to the dungeon setup the citizens voted for.
local votingOramond = MoveEvent()

function votingOramond.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end

	if OramondVoting.getVotesCast(player) < OramondVoting.DUNGEON_VOTES_NEEDED then
		player:teleportTo(fromPosition, true)
		fromPosition:sendMagicEffect(CONST_ME_POFF)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Only those who have cast at least %d votes in the magistrate may use this slime slide.", OramondVoting.DUNGEON_VOTES_NEEDED))
		return true
	end

	local teleport = OramondVoting.dungeonEntrances[OramondVoting.getResult("dungeon")]
	if teleport then
		player:teleportTo(teleport)
		fromPosition:sendMagicEffect(CONST_ME_TELEPORT)
		player:say("Slrrp!", TALKTYPE_MONSTER_SAY)
	end
	return true
end

votingOramond:type("stepin")
votingOramond:aid(42628)
votingOramond:register()
