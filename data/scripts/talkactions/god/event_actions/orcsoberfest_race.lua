-- Fork only: the GM test actions of the Orcsoberfest's the Great Food Race
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_race.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.race), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.race[key]
	end,
})

-- action(name, usage, fn): `/event <name> orcsoberfest [args]`; fn gets args[1] = the action name and
-- args[2..] = what follows the event
local function action(name, usage, fn)
	EventActions.register(ID, {
		actions = {
			[name] = {
				usage = usage,
				run = function(player, args)
					local list = { name }
					for i = 1, #args do
						list[#list + 1] = args[i]
					end
					return fn(player, list)
				end,
			},
		},
	})
end

-- -----------------------------------------------------------------------------------------
-- GM test actions (god), /event <action> orcsoberfest [args]: racereset | racelen <s> | racedog |
-- racewagon <x> [y] | racestatus
-- -----------------------------------------------------------------------------------------
action("racereset", "", function(player)
	if E.R.race then
		E.finish("reset")
	end
	for _, c in ipairs(Game.getSpectators(Position(33767, 31079, 10), false, true, 9, 9, 7, 7)) do
		local p = c:getPlayer()
		if p then
			E.kv(p):set("cooldown", 0)
		end
	end
	E.kv(player):set("cooldown", 0)
	return "race reset (cooldowns of the players in the lobby cleared)"
end)
action("racelen", "<s>", function(player, args)
	local n = tonumber(args and args[2])
	if n and n >= 5 and n <= 300 then
		E.RC.seconds = n
	end
	return "racelen " .. E.RC.seconds .. " s"
end)
-- a dog next to the GM's wagon (or the first running wagon)
action("racedog", "", function(player)
	local r = E.R.race
	if not r then
		return "racedog: no race"
	end
	local _, s = E.seatOf(player)
	if not s or s.state ~= "running" then
		for _, seat in pairs(r.seats) do
			if seat.state == "running" then
				s = seat
				break
			end
		end
	end
	local wagon = s and E.wagonOf(s)
	if not wagon then
		return "racedog: no wagon"
	end
	local wp = wagon:getPosition()
	for _, off in ipairs({ { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 }, { -1, -1 }, { 1, 1 } }) do
		local m = Game.createMonster("Annoying Dog", Position(wp.x + off[1], wp.y + off[2], wp.z), false, false)
		if m then
			r.dogs[#r.dogs + 1] = { cid = m:getId(), eat = 0 }
			return string.format("racedog: a dog at %d,%d next to %s's wagon", wp.x + off[1], wp.y + off[2], s.name)
		end
	end
	return "racedog: no room"
end)
-- move the GM's wagon to x[,y] (the GM one tile east of it): slime, font, dog and finish-line tests
action("racewagon", "<x> [y]", function(player, args)
	local _, s = E.seatOf(player)
	local wagon = s and E.wagonOf(s)
	local x = tonumber(args and args[2])
	if not wagon or not x then
		return "racewagon: no wagon of yours, or no x"
	end
	local y = tonumber(args[3]) or wagon:getPosition().y
	-- in hops of at most 20 tiles, the wagon first: a summon more than 30 tiles from its master is removed
	local cx = wagon:getPosition().x
	repeat
		cx = cx + math.max(-20, math.min(20, x - cx))
		wagon:teleportTo(Position(cx, y, E.TRACK.z))
		player:teleportTo(Position(cx + 1, y, E.TRACK.z))
	until cx == x
	return string.format("racewagon: wagon at %d,%d", x, y)
end)
action("racestatus", "", function(player)
	local r = E.R.race
	local seats = {}
	if r then
		for i, s in pairs(r.seats) do
			local w = E.wagonOf(s)
			local wp = w and w:getPosition()
			seats[#seats + 1] = string.format("%d:%s:%s%s%s%s%s", i, s.name, s.state, wp and string.format("@%d,%d", wp.x, wp.y) or "", w and string.format(":spd%d", w:getSpeed()) or "", s.used > 0 and ":used" or "", s.slowDelta and ":slow" or "")
		end
	end
	local dogs = {}
	if r then
		for _, d in ipairs(r.dogs) do
			local m = Monster(d.cid)
			dogs[#dogs + 1] = m and (m:getName() .. (d.eat > 0 and "(eating)" or "")) or "-"
		end
	end
	return string.format("race: race=%s t=%ds seats=%s dogs=%s meat=%d cooldown=%ds wins=%d", r and "on" or "off", r and math.floor(r.tick * E.RC.tickMs / 1000) or 0, #seats > 0 and table.concat(seats, " ") or "-", #dogs > 0 and table.concat(dogs, ",") or "-", r and #r.meat or 0, math.max(0, (tonumber(E.kv(player):get("cooldown")) or 0) - os.time()), tonumber(E.kv(player):get("wins")) or 0)
end)
