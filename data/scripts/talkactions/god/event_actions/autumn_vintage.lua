-- Fork only: the GM test actions of autumn_vintage for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.autumn_vintage.
local startup = GlobalEvent("EventActions_autumn_vintage")
function startup.onStartup()
	local E = AnnualEvents.internals.autumn_vintage
	local currentOcc = E.currentOcc
	local getWorld = E.getWorld
	local setWorld = E.setWorld
	local runningWorld = E.runningWorld
	local meOf = E.meOf
	local saveMe = E.saveMe
	local rewardActive = E.rewardActive
	local scanVat = E.scanVat
	local stageAt = E.stageAt
	local smoothShare = E.smoothShare
	local setTub = E.setTub
	local clearPests = E.clearPests
	local startNeed = E.startNeed
	local startTreading = E.startTreading
	local act = E.act
	local ID = E.ID
	local BUNCH = E.BUNCH
	local SUGAR = E.SUGAR
	local LOAD_BERRIES = E.LOAD_BERRIES
	local WORLD_GOAL = E.WORLD_GOAL
	local SMOOTH = E.SMOOTH
	local VAT = E.VAT
	local TUB_POS = E.TUB_POS
	local CELLAR_ARRIVAL = E.CELLAR_ARRIVAL
	local THAIS_ARRIVAL = E.THAIS_ARRIVAL
	local STATS = E.STATS
	local vat = E.vat

	EventActions.register(ID, {
		aliases = { "vintage" },
		info = function(player)
			local w = getWorld()
			local smooth, total = smoothShare()
			local dayCount, delivered, years = 0, 0, 0
			if player then
				local r = meOf(player)
				dayCount, delivered = r.dayCount, r.delivered
				for _ in pairs(r.years) do
					years = years + 1
				end
			end
			return string.format(
				"active=%s occ=%s phase=%s need=%s left=%d smooth=%d/%d loads=%d/%d berries=%d/%d result=%d potions=%s until=%s today=%d delivered=%d years=%d (bunches=%d steps=%d this process)",
				tostring(EventsScheduler.isActive(ID)),
				AnnualEvents.formatTime(currentOcc()),
				vat.phase,
				tostring(vat.need),
				vat.needLeft or 0,
				smooth,
				total,
				w.loads,
				WORLD_GOAL,
				w.berries,
				LOAD_BERRIES,
				tonumber(w.result) or 0,
				tostring(rewardActive()),
				AnnualEvents.formatTime(tonumber(w.rewardUntil) or 0),
				dayCount,
				delivered,
				years,
				STATS.bunches,
				STATS.steps
			)
		end,
		areas = {
			{ name = "the vat (cellar)", box = { x1 = VAT.x1, y1 = VAT.y1, z1 = VAT.z, x2 = VAT.x2, y2 = VAT.y2, z2 = VAT.z } },
			{ name = "the tub", pos = TUB_POS },
			{ name = "cellar arrival", pos = CELLAR_ARRIVAL },
			{ name = "Thais arrival", pos = THAIS_ARRIVAL },
		},
		actions = {
			berries = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event berries autumn_vintage <n>"
				end
				local w = runningWorld()
				w.berries = n
				setWorld(w)
				if w.berries >= LOAD_BERRIES and vat.phase ~= "tread" then
					startTreading()
				end
				return "vat berries " .. w.berries
			end),
			loads = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event loads autumn_vintage <n>"
				end
				local w = runningWorld()
				w.loads = n
				setWorld(w)
				setTub(w.loads)
				return "world loads set to " .. w.loads
			end),
			need = act("<sugar|water|pests> [n]", function(player, args)
				local what = args[1]
				if not (what == "sugar" or what == "water" or what == "pests") or vat.phase ~= "tread" then
					return "usage: /event need autumn_vintage <sugar|water|pests> [n] (while treading)"
				end
				startNeed(what)
				if tonumber(args[2]) and what ~= "pests" then
					vat.needLeft = tonumber(args[2])
				end
				return string.format("need %s (%d)", what, vat.needLeft)
			end),
			killpests = act("", function()
				local n = #vat.pests
				clearPests()
				return string.format("%d berrypests removed", n)
			end),
			smooth = act("", function(player)
				if vat.phase ~= "tread" then
					return "the vat is not being trodden"
				end
				-- all but the tile under the GM smooth: one step finishes the load
				local here = player:getPosition()
				for _, pos in ipairs(scanVat()) do
					local _, g = stageAt(pos)
					local want = (pos.x == here.x and pos.y == here.y) and SMOOTH - 1 or SMOOTH
					if g and g:getId() ~= want then
						g:transform(want)
					end
				end
				vat.needsDone = { true, true }
				return "vat smooth except your tile"
			end),
			regress = act("", function()
				for k in pairs(vat.last) do
					vat.last[k] = 0
				end
				return "every tile slips on the next tick"
			end),
			daily = act("", function(player)
				local r = meOf(player)
				r.dayStart, r.dayCount = 0, 0
				saveMe(player, r)
				return "your daily count was reset"
			end),
			reset = act("", function(player)
				player:kv():scoped(ID):remove("me")
				for _, id in ipairs({ SUGAR, BUNCH }) do
					local n = player:getItemCount(id)
					if n > 0 then
						player:removeItem(id, n)
					end
				end
				return "your Autumn Vintage record was cleared"
			end),
		},
	})
	return true
end
startup:register()
