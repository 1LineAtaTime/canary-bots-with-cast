-- Fork only: the GM test actions of the Orcsoberfest's Do not Feed the Porker
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_porker.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.porker), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.porker[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: porkerstatus | porkerreset | porkerfeed <n> [other] | porkerfood [id] [x,y,z] |
-- porkerpoints | porkerfat <s> | porkerhit <dmg> [other] (a physical hit on the Fat Porker from the subject)
-- -----------------------------------------------------------------------------------------
local function subject(player, args)
	return O.subjectOf and O.subjectOf(player, args) or player
end

action("porkerstatus", "[other]", function(player, args)
	local p = subject(player, args)
	local it = E.porkerItem()
	local untilTs = tonumber(E.kv(p):get("cooldown")) or 0
	return string.format("porker: count=%d/%d item=%s fat=%s fed(%s)=%d cooldown=%ds wins=%d", E.S.count, E.PK.need, it and tostring(it:getId()) or "-", E.S.fatId and "yes" or "no", p:getName(), E.S.fed[p:getGuid()] or 0, math.max(0, untilTs - os.time()), tonumber(E.kv(p):get("wins")) or 0)
end)
action("porkerreset", "[other]", function(player, args)
	local p = subject(player, args)
	E.kv(p):set("cooldown", 0)
	E.resetSty("gm")
	return "porker reset, cooldown cleared for " .. p:getName()
end)
action("porkerfeed", "<n> [other]", function(player, args)
	local p = subject(player, args)
	local n = tonumber(args and args[2]) or 1
	n = math.max(1, math.min(E.PK.need, n))
	local ok = O.porkerFeed(p, n)
	return string.format("porkerfeed %s +%d %s: count=%d/%d", p:getName(), n, ok and "eaten" or "refused", E.S.count, E.PK.need)
end)
action("porkerfood", "[id] [x,y,z]", function(player, args)
	local id = tonumber(args and args[2])
	local where = id and args[3] or (args and args[2]) or ""
	if not id or not E.FOOD_SET[id] then
		id = E.FOODS[math.random(#E.FOODS)]
	end
	local x, y, z = where:match("(%d+),(%d+),(%d+)")
	local pos = x and Position(tonumber(x), tonumber(y), tonumber(z)) or player:getPosition()
	local it = Game.createItem(id, 1, pos)
	if it then
		it:decay()
	end
	return string.format("porkerfood %s at %d,%d,%d", it and ItemType(it:getId()):getName() or "none", pos.x, pos.y, pos.z)
end)
action("porkerpoints", "", function()
	local out = {}
	for _, n in ipairs({ 0, 1, 2, 10, 25, 49, 50, 300 }) do
		out[#out + 1] = string.format("%d->%d", n, E.pointsFor(n))
	end
	return "porkerpoints " .. table.concat(out, " ")
end)
action("porkerfat", "<s>", function(player, args)
	local n = tonumber(args and args[2])
	if n and n >= 10 and n <= 3600 then
		E.PK.fatSeconds = n
	end
	return "porkerfat " .. E.PK.fatSeconds .. " s"
end)
action("porkerhit", "<dmg> [other]", function(player, args)
	local p = subject(player, args)
	local n = tonumber(args and args[2]) or 1000
	local fat = E.S.fatId and Creature(E.S.fatId)
	if not fat then
		return "porkerhit: no Fat Porker"
	end
	doTargetCombatHealth(p, fat, COMBAT_PHYSICALDAMAGE, -n, -n, CONST_ME_DRAWBLOOD)
	return string.format("porkerhit %s -%d", p:getName(), n)
end)
