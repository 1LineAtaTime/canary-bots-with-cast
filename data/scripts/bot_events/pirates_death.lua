-- Fork only: bot players at A Pirate's Death to Me (data-otservbr-global/scripts/annual_events/pirates_death/). Bots never
-- take part (no C++ EventId yet): Smaralda, the crystal ball and the lever refuse bot players.

PiratesDeath = PiratesDeath or {}

function PiratesDeath.staysOut(player)
	return player:isBotPlayer()
end
