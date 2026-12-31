-- Fork only: the GM test actions of the Orcsoberfest's the Great Schnitzel Hunt
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_schnitzel.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.schnitzel), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.schnitzel[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: schnitzelstatus [other] | schnitzelmove [town] |
-- schnitzelpoints <n> [other] | schnitzelgrinder [other] (a fresh grinder in the subject's backpack) | schnitzelhp <hp> |
-- schnitzelround <s> | schnitzelage <s> (every spawn born <s> seconds ago) | schnitzelkill (the spawn nearest to the
-- GM dies) | schnitzelspend <n> [other] | schnitzelgo other
-- -----------------------------------------------------------------------------------------
local function subject(player, args)
	return O.subjectOf and O.subjectOf(player, args) or player
end

action("schnitzelstatus", "[other]", function(player, args)
	local p = subject(player, args)
	local boss = E.bossCreature()
	local n = 0
	for _ in pairs(E.S.spawns) do
		n = n + 1
	end
	local c = E.S.cauldronPos
	return string.format("schnitzel: round=%d town=%s cauldron=%s left=%ds hp=%s spawns=%d points(%s)=%d used=%d", E.S.round, E.S.town or "-", c and string.format("%d,%d,%d", c.x, c.y, c.z) or "-", E.S.endsAt and math.max(0, E.S.endsAt - os.time()) or 0, boss and string.format("%d/%d", boss:getHealth(), boss:getMaxHealth()) or "-", n, p:getName(), O.schnitzelPoints(p), E.S.used[p:getGuid()] or 0)
end)
action("schnitzelmove", "[town]", function(player, args)
	local want = args and args[2]
	local idx
	if want then
		for i, t in ipairs(E.TOWNS) do
			if t[1]:lower():gsub("[^%a]", "") == want:lower():gsub("[^%a]", "") then
				idx = i
			end
		end
	end
	E.endRound("gm", false)
	local ok = E.startRound(idx, "gm")
	return string.format("schnitzelmove %s: %s", ok and "ok" or "failed", E.S.town or "-")
end)
action("schnitzelpoints", "[n] [other]", function(player, args)
	local p = subject(player, args)
	local n = tonumber(args and args[2])
	if n then
		E.setPoints(p, n)
	end
	return string.format("schnitzelpoints %s=%d", p:getName(), O.schnitzelPoints(p))
end)
action("schnitzelgrinder", "[other]", function(player, args)
	local p = subject(player, args)
	local it = p:addItem(E.GRINDER, 1)
	if it then
		it:decay()
	end
	return string.format("schnitzelgrinder %s: %s", p:getName(), it and "given" or "failed")
end)
action("schnitzelhp", "<hp>", function(player, args)
	local boss = E.bossCreature()
	local n = tonumber(args and args[2])
	if not boss then
		return "schnitzelhp: no Great Schnitzel"
	end
	if n and n >= 1 then
		boss:addHealth(math.floor(n) - boss:getHealth())
	end
	return string.format("schnitzelhp %d/%d", boss:getHealth(), boss:getMaxHealth())
end)
action("schnitzelround", "<s>", function(player, args)
	local n = tonumber(args and args[2])
	if n and n >= 10 and n <= 4 * 3600 then
		E.SZ.round = n
		if E.S.town then
			if E.S.endEvent then
				stopEvent(E.S.endEvent)
			end
			E.S.endsAt = os.time() + n
			E.S.endEvent = addEvent(E.endRound, n * 1000, "relocation", true)
		end
	end
	return "schnitzelround " .. E.SZ.round .. " s"
end)
action("schnitzelage", "<s>", function(player, args)
	local n = tonumber(args and args[2]) or 0
	for cid in pairs(E.S.spawns) do
		E.S.spawns[cid] = os.time() - n
	end
	return "schnitzelage " .. n .. " s"
end)
-- schnitzelkill: the spawn nearest to the GM dies (its death event decides the grinder)
action("schnitzelkill", "", function(player)
	local best, bestD
	for cid in pairs(E.S.spawns) do
		local m = Creature(cid)
		if m then
			local d = m:getPosition():getDistance(player:getPosition())
			if not bestD or d < bestD then
				best, bestD = m, d
			end
		end
	end
	if not best then
		return "schnitzelkill: no spawn"
	end
	best:addHealth(-best:getHealth())
	return "schnitzelkill done"
end)
action("schnitzelspend", "<n> [other]", function(player, args)
	local p = subject(player, args)
	local n = tonumber(args and args[2]) or 10
	local ok = O.schnitzelSpend(p, n)
	return string.format("schnitzelspend %s %d: %s, %d left", p:getName(), n, ok and "spent" or "refused", O.schnitzelPoints(p))
end)
-- schnitzelgo [other]: the subject stands just south of the cauldron, which moves town to town (the scenario
-- walks north into it)
action("schnitzelgo", "[other]", function(player, args)
	local p = subject(player, args)
	local c = E.S.cauldronPos
	if not c then
		return "schnitzelgo: no cauldron"
	end
	local to = Position(c.x, c.y + 1, c.z)
	p:teleportTo(to)
	return string.format("schnitzelgo %s to %d,%d,%d", p:getName(), to.x, to.y, to.z)
end)
