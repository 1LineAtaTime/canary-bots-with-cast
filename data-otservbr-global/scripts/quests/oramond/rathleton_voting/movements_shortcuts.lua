-- Slime slides back to Rathleton from the hunting grounds: only the shortcut the citizens voted for works.
local shortcuts = MoveEvent()

function shortcuts.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end

	local slide = OramondVoting.shortcutSlides[OramondVoting.getResult("shortcut")]
	if not slide or slide.x ~= position.x or slide.y ~= position.y or slide.z ~= position.z then
		return true
	end

	player:teleportTo(OramondVoting.SHORTCUT_DESTINATION)
	position:sendMagicEffect(CONST_ME_GREEN_RINGS)
	player:say("Slrrp!", TALKTYPE_MONSTER_SAY)
	player:getPosition():sendMagicEffect(CONST_ME_TELEPORT)
	return true
end

shortcuts:type("stepin")
for _, position in pairs(OramondVoting.shortcutSlides) do
	shortcuts:position(position)
end
shortcuts:register()
