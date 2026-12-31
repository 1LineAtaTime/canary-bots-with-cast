-- Fork only: bot players at Nimmersatt's Lair (data-otservbr-global/scripts/annual_events/nimmersatt/). Bots never ride with
-- Rascalio (no C++ EventId yet) and get no raid message at login; nothing else leads to the island.

Nimmersatt = Nimmersatt or {}

function Nimmersatt.staysOut(player)
	return player:isBotPlayer()
end
