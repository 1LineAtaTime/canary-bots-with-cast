-- Fork only: the GM test actions of bewitched for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.bewitched.
local startup = GlobalEvent("EventActions_bewitched")
function startup.onStartup()
	local E = AnnualEvents.internals.bewitched
	local plural = E.plural
	local currentOcc = E.currentOcc
	local getWorld = E.getWorld
	local setWorld = E.setWorld
	local runningWorld = E.runningWorld
	local rewardActive = E.rewardActive
	local meOf = E.meOf
	local saveMe = E.saveMe
	local showAltars = E.showAltars
	local aliveRaid = E.aliveRaid
	local clearRaid = E.clearRaid
	local spawnRaid = E.spawnRaid
	local nextPhase = E.nextPhase
	local withBonus = E.withBonus
	local act = E.act
	local ID = E.ID
	local NEED = E.NEED
	local INGREDIENTS = E.INGREDIENTS
	local CAULDRON_POS = E.CAULDRON_POS
	local ALTARS = E.ALTARS
	local RAID_BOX = E.RAID_BOX
	local STATS = E.STATS
	local raid = E.raid

	EventActions.register(ID, {
		info = function(player)
			local w = getWorld()
			local r = player and meOf(player) or { favour = 0, ingredients = 0, wood = 0, ravenYear = 0 }
			return string.format(
				"active=%s occ=%s phase=%d ing=%s got=%d/%d result=%d xp=%s until=%s raiders=%d nextRaid=%s favour=%d ingredients=%d wood=%d ravenYear=%d (ingredients=%d wood=%d raids=%d lords=%d this process)",
				tostring(EventsScheduler.isActive(ID)),
				AnnualEvents.formatTime(currentOcc()),
				w.phase,
				plural(w.ing),
				w.got,
				NEED,
				w.result,
				tostring(rewardActive()),
				AnnualEvents.formatTime(tonumber(w.rewardUntil) or 0),
				aliveRaid(),
				raid.nextTick > 0 and AnnualEvents.formatTime(raid.nextTick) or "-",
				r.favour,
				r.ingredients,
				r.wood,
				r.ravenYear,
				STATS.ingredients,
				STATS.wood,
				STATS.raids,
				STATS.lords
			)
		end,
		areas = {
			{ name = "the cauldron", pos = CAULDRON_POS },
			{ name = "the altars", positions = ALTARS },
			{ name = "raid area (floor below)", box = { x1 = RAID_BOX.x1, y1 = RAID_BOX.y1, z1 = RAID_BOX.z, x2 = RAID_BOX.x2, y2 = RAID_BOX.y2, z2 = RAID_BOX.z } },
		},
		actions = {
			next = act("", function()
				if not EventsScheduler.isActive(ID) then
					return "bewitched is not active"
				end
				local w = runningWorld()
				if w.result ~= 0 then
					return "the event is over (result " .. w.result .. ")"
				end
				local ok = nextPhase(w, w.phase + 1, "GM")
				w = getWorld()
				return ok and string.format("phase %d: %s", w.phase, plural(w.ing)) or "phase short -> FAILED"
			end),
			got = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event got bewitched <n>"
				end
				local w = runningWorld()
				w.got = n
				setWorld(w)
				return string.format("cauldron %d/%d %s", w.got, NEED, plural(w.ing))
			end),
			ing = act("<itemId>", function(player, args)
				local n = tonumber(args[1]) or 0
				if not INGREDIENTS[n] then
					return "usage: /event ing bewitched <ingredient item id>"
				end
				local w = runningWorld()
				w.ing = n
				setWorld(w)
				showAltars(w.ing)
				return "ingredient " .. plural(w.ing)
			end),
			raid = act("[lord]", function(player, args)
				local made, lord = spawnRaid(args[1] == "lord", "GM")
				return string.format("raid: %d bane bringers%s", made, lord and " + the Bane Lord" or "")
			end),
			clearraid = act("", function()
				local n = aliveRaid()
				clearRaid()
				return n .. " raiders removed"
			end),
			favour = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event favour bewitched <n>"
				end
				local r = meOf(player)
				r.favour = n
				saveMe(player, r)
				return "your favour is " .. r.favour
			end),
			reset = act("", function(player)
				player:kv():scoped(ID):remove("me")
				return "your Bewitched record was cleared"
			end),
			result = act("<0|1|2>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event result bewitched <n>"
				end
				local w = runningWorld()
				w.result = n
				setWorld(w)
				if w.result == 0 and EventsScheduler.isActive(ID) then
					showAltars(w.ing)
				end
				return "result set to " .. w.result
			end),
			xptest = act("", function()
				-- the experience hook's arithmetic (a god character gains no experience)
				return string.format("xp 1000 -> %d", withBonus(1000))
			end),
		},
	})
	return true
end
startup:register()
