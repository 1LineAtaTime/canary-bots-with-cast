-- Fork only: the GM test actions of the Orcsoberfest's Whack the Orc
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_whack.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.whack), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.whack[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: whackreset | whackspawn off|auto |
-- whackhead x,y,z orc|cat | whacklen <s> | whackpoints | whackend | whackstatus
-- -----------------------------------------------------------------------------------------
action("whackreset", "", function(player)
	if E.S.game then
		E.finish("gm")
	end
	E.kv(player):set("cooldown", 0)
	return "whack the orc cooldown reset"
end)
action("whackspawn", "on|off|auto", function(player, args)
	local v = ((args and args[2]) or "auto"):lower()
	O.whackSpawn = v == "off" and function()
		return false
	end or nil
	return "whackspawn " .. v
end)
action("whackhead", "<x,y,z> [orc|cat]", function(player, args)
	local g = E.S.game
	local x, y, z = ((args and args[2]) or ""):match("(%d+),(%d+),(%d+)")
	if not g or not x then
		return "whackhead: no game or no position"
	end
	local kind = ((args and args[3]) or "orc"):lower() == "cat" and E.CAT or E.ORC
	local ok = E.raiseHead(g, Position(tonumber(x), tonumber(y), tonumber(z)), kind, 60)
	return string.format("whackhead %s,%s,%s %s %s", x, y, z, kind == E.CAT and "cat" or "orc", ok and "up" or "no trap")
end)
action("whacklen", "<s>", function(player, args)
	local n = tonumber(args and args[2])
	if n and n >= 5 and n <= 600 then
		E.WH.roundSeconds = n
	end
	return "whacklen " .. E.WH.roundSeconds .. " s"
end)
action("whackpoints", "", function()
	local out = {}
	for _, n in ipairs({ 0, 7, 8, 10, 11, 14, 15, 30 }) do
		out[#out + 1] = string.format("%d->%d", n, E.pointsFor(n))
	end
	return "whackpoints " .. table.concat(out, " ")
end)
action("whackend", "", function()
	if not E.S.game then
		return "whackend: no game"
	end
	E.S.game.endTs = 0
	return "whackend: the round ends at the next tick"
end)
action("whackstatus", "", function(player)
	local g = E.S.game
	local up = 0
	if g then
		for _ in pairs(g.heads) do
			up = up + 1
		end
	end
	local untilTs = tonumber(E.kv(player):get("cooldown")) or 0
	return string.format("whack: traps=%d game=%s hits=%d heads=%d left=%ds cooldown=%ds wins=%d", #E.TRAPS, g and g.name or "-", g and g.hits or 0, up, g and math.max(0, g.endTs - os.time()) or 0, math.max(0, untilTs - os.time()), tonumber(E.kv(player):get("wins")) or 0)
end)
