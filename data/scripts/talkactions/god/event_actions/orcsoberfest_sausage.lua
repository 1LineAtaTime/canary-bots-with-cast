-- Fork only: the GM test actions of the Orcsoberfest's the Sausage Eating Contest
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_sausage.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.sausage), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.sausage[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: sausagereset | sausagekind <id>|auto |
-- sausagelen <s> | sausagehungry | sausagestatus
-- -----------------------------------------------------------------------------------------
action("sausagereset", "", function(player)
	if E.S.contest then
		for i, s in pairs(E.S.contest.seats) do
			E.throwOut(i, s, nil)
		end
		E.finish()
	end
	for _, c in ipairs(Game.getSpectators(Position(33882, 31076, 7), false, true, 7, 7, 5, 5)) do
		local p = c:getPlayer()
		if p then
			E.kv(p):set("cooldown", 0)
		end
	end
	E.kv(player):set("cooldown", 0)
	return "sausage contest reset (cooldowns of the players around cleared)"
end)
action("sausagekind", "<id>|auto", function(player, args)
	local n = tonumber(args and args[2])
	O.sausageKind = (n and E.SAUSAGES[n]) and function()
		return n
	end or nil
	return "sausagekind " .. (O.sausageKind and tostring(n) or "auto")
end)
action("sausagelen", "<s>", function(player, args)
	local n = tonumber(args and args[2])
	if n and n >= 3 and n <= 120 then
		E.SC.roundSeconds = n
	end
	return "sausagelen " .. E.SC.roundSeconds .. " s"
end)
action("sausagehungry", "", function(player)
	local n = 0
	for _, c in ipairs(Game.getSpectators(Position(33882, 31076, 7), false, true, 7, 7, 5, 5)) do
		local p = c:getPlayer()
		if p then
			p:removeCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
			n = n + 1
		end
	end
	return string.format("sausagehungry: %d players hungry", n)
end)
action("sausagestatus", "", function(player)
	local c = E.S.contest
	local seats = {}
	if c then
		for i, s in pairs(c.seats) do
			seats[#seats + 1] = string.format("%d:%s%s", i, s.name, s.out and "(out)" or "")
		end
	end
	local plates = {}
	for i = 1, #E.BOOTHS do
		local item = E.plateItem(E.BOOTHS[i].plate)
		plates[#plates + 1] = item and tostring(item:getId()) or "-"
	end
	local cond = player:getCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
	return string.format("sausage: contest=%s round=%d seats=%s plates=%s food=%ds cooldown=%ds wins=%d", c and "on" or "off", c and c.round or 0, #seats > 0 and table.concat(seats, " ") or "-", table.concat(plates, ","), cond and math.floor(cond:getTicks() / 1000) or 0, math.max(0, (tonumber(E.kv(player):get("cooldown")) or 0) - os.time()), tonumber(E.kv(player):get("wins")) or 0)
end)
