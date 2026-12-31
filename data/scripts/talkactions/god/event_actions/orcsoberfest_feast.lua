-- Fork only: the GM test actions of the Orcsoberfest's King Chuck's feast
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_feast.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.feast), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.feast[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: feaststatus [other] | feastreset [other] (abort +
-- clear the cooldown) | feastcool <count> <secondsAgo> [other] | feastwant <item id> (the next wish) | feaststage <n> |
-- feastlen <s> | feastpush (the nearest elemental onto the nearest armed trap) | feastherd (the captured beers to the
-- casks) | feastchuck (the angry king next to the strong orger beer) | feasttreasurehp <hp> | feastfurnish |
-- feastat <x> <y> [other] | feastnohit on|off | feasthit <elemental|chuck> <n> [other]
-- -----------------------------------------------------------------------------------------
local function subject(player, args)
	return O.subjectOf and O.subjectOf(player, args) or player
end

action("feaststatus", "[other]", function(player, args)
	local p = subject(player, args)
	local f = E.F.feast
	local wait = E.cooldownOf(p)
	local list = {}
	if f then
		for _, s in pairs(f.players) do
			list[#list + 1] = string.format("%s(h%d/c%d)", s.name, s.hits, s.chuckHits)
		end
	end
	local t = f and E.creature(f.treasure)
	return string.format(
		"feast: on=%s stage=%s(%s) left=%ds players=%s wish=%s made=%d elementals=%d captured=%d delivered=%d drinks=%d beer=%s treasure=%s count(%s)=%s cooldown=%ds",
		f and "yes" or "no",
		f and f.stage or 0,
		f and E.STAGES[f.stage] or "-",
		f and math.max(0, f.endsAt - os.time()) or 0,
		#list > 0 and table.concat(list, ",") or "-",
		f and f.wish and tostring(E.INGREDIENTS[f.wish.idx].item) or "-",
		f and f.made or 0,
		f and E.countMobs(f, "elemental") or 0,
		f and E.countMobs(f, "captured") or 0,
		f and f.delivered or 0,
		f and f.drinks or 0,
		f and E.creature(f.beer) and "yes" or "no",
		t and string.format("%d/%d", t:getHealth(), t:getMaxHealth()) or "-",
		p:getName(),
		tostring(E.kv(p):get("count") or 0),
		wait
	)
end)
action("feastreset", "[other]", function(player, args)
	local p = subject(player, args)
	if E.F.feast then
		E.finish("reset")
	end
	E.kv(p):set("count", 0)
	E.kv(p):set("last", 0)
	return "feastreset: " .. p:getName()
end)
action("feastcool", "<count> <secondsAgo> [other]", function(player, args)
	local p = subject(player, args)
	local n, ago = tonumber(args and args[2]) or 0, tonumber(args and args[3]) or 0
	E.kv(p):set("count", n)
	E.kv(p):set("last", os.time() - ago)
	return string.format("feastcool %s count=%d last=-%ds cooldown=%ds", p:getName(), n, ago, E.cooldownOf(p))
end)
action("feastwant", "<item id>", function(player, args)
	local f = E.F.feast
	local id = tonumber(args and args[2])
	local g = id and E.BY_ITEM[id]
	if not f or not g then
		return "feastwant: no feast or unknown item"
	end
	f.forceWish = g.idx
	if f.wish then
		f.wish = nil
		f.nextWish = os.time()
	end
	return "feastwant " .. id
end)
action("feaststage", "<n>", function(player, args)
	local n = tonumber(args and args[2])
	local f = E.F.feast
	if not f or not n or not E.STAGES[n] then
		return "feaststage: no feast or bad stage"
	end
	E.removeMobs()
	E.placeChuck()
	E.enterStage(n)
	return "feaststage " .. n .. " " .. E.STAGES[n]
end)
action("feastlen", "<s>", function(player, args)
	local n = tonumber(args and args[2])
	local f = E.F.feast
	if n and n >= 5 then
		if f then
			f.endsAt = os.time() + n
		else
			E.FT.seconds = n
		end
	end
	return string.format("feastlen %d s", f and (f.endsAt - os.time()) or E.FT.seconds)
end)
-- the nearest elemental onto the nearest armed trap (a teleport onto it runs the trap's step-in)
action("feastpush", "", function(player)
	local f = E.F.feast
	if not f then
		return "feastpush: no feast"
	end
	local me = player:getPosition()
	local trapPos, bestT
	for x = E.ARENA.fromX, E.ARENA.toX do
		for y = E.ARENA.fromY, E.ARENA.toY do
			local pos = Position(x, y, E.ARENA.z)
			local tile = Tile(pos)
			if tile and tile:getItemById(E.TRAP_ARMED) then
				local d = pos:getDistance(me)
				if not bestT or d < bestT then
					trapPos, bestT = pos, d
				end
			end
		end
	end
	local el, bestE
	for cid, k in pairs(f.mobs) do
		local c = E.creature(cid)
		if c and k == "elemental" then
			local d = c:getPosition():getDistance(me)
			if not bestE or d < bestE then
				el, bestE = c, d
			end
		end
	end
	if not trapPos or not el then
		return "feastpush: no armed trap or no elemental"
	end
	el:teleportTo(trapPos)
	return string.format("feastpush: elemental to %d,%d", trapPos.x, trapPos.y)
end)
action("feastherd", "", function(player)
	local f = E.F.feast
	if not f then
		return "feastherd: no feast"
	end
	local n = 0
	for cid, k in pairs(f.mobs) do
		local c = E.creature(cid)
		if c and k == "captured" then
			c:teleportTo(Position(33791 + n % 3, 31104 + math.floor(n / 3), 10))
			n = n + 1
		end
	end
	return "feastherd " .. n
end)
action("feastchuck", "", function(player)
	local f = E.F.feast
	local a, b = f and E.creature(f.angry), f and E.creature(f.beer)
	if not a or not b then
		return "feastchuck: no angry king or no beer"
	end
	local bp = b:getPosition()
	for _, off in ipairs({ { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 }, { -1, -1 }, { 1, 1 }, { -1, 1 }, { 1, -1 } }) do
		local pos = Position(bp.x + off[1], bp.y + off[2], bp.z)
		local tile = Tile(pos)
		if tile and not tile:getTopCreature() and not tile:hasProperty(CONST_PROP_BLOCKSOLID) then
			a:teleportTo(pos)
			return string.format("feastchuck: the king to %d,%d", pos.x, pos.y)
		end
	end
	return "feastchuck: no room"
end)
action("feasttreasurehp", "<hp>", function(player, args)
	local f = E.F.feast
	local t = f and E.creature(f.treasure)
	local n = tonumber(args and args[2])
	if not t then
		return "feasttreasurehp: no treasure"
	end
	if n and n >= 1 then
		t:addHealth(math.floor(n) - t:getHealth())
	end
	return string.format("feasttreasurehp %d/%d", t:getHealth(), t:getMaxHealth())
end)
-- feastat <x> <y> [other]: the subject to x,y on z10 (the arena and the lever room)
action("feastat", "<x> <y> [other]", function(player, args)
	local p = subject(player, args)
	local x, y = tonumber(args and args[2]), tonumber(args and args[3])
	if not x or not y then
		return "feastat: no x y"
	end
	p:teleportTo(Position(x, y, 10))
	return string.format("feastat %s %d,%d", p:getName(), x, y)
end)
-- feastnohit on|off: the elementals' and the angry king's hits off (scenario steps stay deterministic)
action("feastnohit", "on|off", function(player, args)
	local f = E.F.feast
	if not f then
		return "feastnohit: no feast"
	end
	f.noHits = (args and args[2]) ~= "off"
	return "feastnohit " .. tostring(f.noHits)
end)
-- feasthit <elemental|chuck> <n> [other]: n hits on the subject
action("feasthit", "<elemental|chuck> <n> [other]", function(player, args)
	local p = subject(player, args)
	local f = E.F.feast
	local kind = args and args[2] == "chuck" and "chuck" or "elemental"
	local n = tonumber(args and args[3]) or 1
	if not f or not f.players[p:getGuid()] then
		return "feasthit: no feast or not a participant"
	end
	for _ = 1, n do
		E.hitPlayer(f, p, kind)
	end
	return string.format("feasthit %s %s x%d", p:getName(), kind, n)
end)
action("feastfurnish", "", function()
	E.furnish()
	return "feastfurnish done"
end)
