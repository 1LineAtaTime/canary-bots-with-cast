-- Fork only: bot players at Last Creep Standing (data-otservbr-global/scripts/annual_events/last_creep_standing/).
-- Casper gives bots the Shapechanger as anyone (EventId LCS_ROUND); a round takes at most
-- BOT_ROUND_CAP bots from the carpet, never more, so the eight teleporters and the white floor stay a player's
-- challenge (the cap is logged with the real players on the carpet). Since that change a bot earns the
-- chest's ring and Casper's reward boxes as a player does (a playerbot's play counts like a player's).

LastCreep = LastCreep or {}

local BOT_ROUND_CAP = 6 -- own default: bots a round takes at most

function LastCreep.takeFromCarpet(players, k)
	local out, real, taken, left = {}, 0, 0, 0
	for _, p in ipairs(players) do
		if not p:isBotPlayer() then
			real = real + 1
			out[#out + 1] = p
		elseif taken >= BOT_ROUND_CAP then
			left = left + 1
		else
			out[#out + 1] = p
			if p:isPremium() then
				taken = taken + 1
			end
		end
	end
	logger.info("[Annual Events] {}", string.format("last_creep_standing: round %s carpet: %d real player(s), %d bot(s) taken, %d bot(s) left out (cap %d)", tostring(k), real, taken, left, BOT_ROUND_CAP))
	return out
end

function LastCreep.noRewards(player)
	return false
end
