-- Fork only: the GM test actions of lightbearer for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.lightbearer.
local startup = GlobalEvent("EventActions_lightbearer")
function startup.onStartup()
	local E = AnnualEvents.internals.lightbearer
	local getWorld = E.getWorld
	local remaining = E.remaining
	local playerLit = E.playerLit
	local bitCount = E.bitCount
	local fail = E.fail
	local rewardActive = E.rewardActive
	local enterRewardPhase = E.enterRewardPhase
	local ID = E.ID
	local RUNNING = E.RUNNING
	local BASINS = E.BASINS

	EventActions.register(ID, {
		info = function()
			local w = getWorld()
			if not w then
				return "no Lightbearer state"
			end
			local now = os.time()
			local lines = { string.format("result=%d occ=%s active=%s reward=%s", tonumber(w.result) or 0, AnnualEvents.formatTime(tonumber(w.occ) or 0), tostring(EventsScheduler.isActive(ID)), tostring(rewardActive() and true or false)) }
			for i, b in ipairs(BASINS) do
				lines[#lines + 1] = string.format("%d %s: %d min left, lit %d times", i, b.name, math.max(0, math.ceil(remaining(w, i, now) / 60)), tonumber(w["n" .. i]) or 0)
			end
			return lines
		end,
		areas = function()
			local list = {}
			for i, b in ipairs(BASINS) do
				list[#list + 1] = { name = string.format("basin %d %s", i, b.name), pos = b.pos }
			end
			return list
		end,
		actions = {
			fail = {
				usage = "[basin]",
				run = function(player, args)
					local w = getWorld()
					if not (w and tonumber(w.result) == RUNNING) then
						return "the Lightbearer is not running"
					end
					fail(w, tonumber(args[1]) or 1, os.time())
					return "the world failed"
				end,
			},
			reward = {
				run = function()
					return "reward phase: " .. tostring(enterRewardPhase("gm"))
				end,
			},
			mine = {
				run = function(player)
					local w = getWorld()
					local mask = playerLit(player, tonumber(w and w.occ) or 0)
					return string.format("you lit %d basins (mask %d)", bitCount(mask), mask)
				end,
			},
		},
	})
	return true
end
startup:register()
