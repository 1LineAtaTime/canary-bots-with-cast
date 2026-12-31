-- Fork only: bot players at Rise of Devovorga (data-otservbr-global/scripts/annual_events/devovorga/devovorga.lua).
-- Bot players pass the Vengoth gate and the incarnation portals only on a Rise of Devovorga event run (the
-- bot engine's strategy); any other bot walk is turned back.
-- Their logins stay out of the login message log line.

Devovorga = Devovorga or {}

local function onDevovorgaRun(player)
	if not Game.botCommand then
		return false
	end
	local reply = Game.botCommand(player:getName(), "event onrun", "devovorga")
	return type(reply) == "string" and reply:find("onrun devo_", 1, true) ~= nil
end

function Devovorga.turnBack(player)
	return player:isBotPlayer() and not onDevovorgaRun(player)
end

function Devovorga.quietLogin(player)
	return player:isBotPlayer()
end
