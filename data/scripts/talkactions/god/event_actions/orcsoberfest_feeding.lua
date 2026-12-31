-- Fork only: the GM test actions of the Orcsoberfest's the Feeding Grounds
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_feeding.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.feeding), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.feeding[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: feedingstatus [other] | feedingaccess <s> [other] |
-- feedingvomit (a puddle next to the subject) | feedingvomitcool <s> [other] | feedingcheck (the 2-hour check now) |
-- feedingto <outside|exit|feast|ladder|hole> [other] (outside = next to the entry teleport) | feedingwhere [other] |
-- feedingclear [r]
-- -----------------------------------------------------------------------------------------
local function subject(player, args)
	return O.subjectOf and O.subjectOf(player, args) or player
end

action("feedingstatus", "[other]", function(player, args)
	local p = subject(player, args)
	local count = {}
	for cid, name in pairs(E.S.mobs) do
		if Creature(cid) then
			count[name] = (count[name] or 0) + 1
		end
	end
	return string.format(
		"feeding: built=%s walk=%d orger=%d loricate=%d bellicose=%d vomit=%d access(%s)=%ds schnitzel=%d vomitcool=%ds",
		tostring(E.S.built == true),
		E.S.walk and #E.S.walk or 0,
		count["Orger"] or 0,
		count["Loricate Orger"] or 0,
		count["Bellicose Orger"] or 0,
		E.vomitCount(),
		p:getName(),
		E.accessLeft(p),
		O.schnitzelPoints and O.schnitzelPoints(p) or 0,
		math.max(0, (tonumber(E.kv(p):get("vomit")) or 0) - os.time())
	)
end)
action("feedingaccess", "<s> [other]", function(player, args)
	local p = subject(player, args)
	local n = tonumber(args and args[2]) or 0
	E.kv(p):set("until", os.time() + n)
	return string.format("feedingaccess %s %d s", p:getName(), E.accessLeft(p))
end)
action("feedingvomit", "[other]", function(player, args)
	local pos = subject(player, args):getPosition()
	for _, off in ipairs({ { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }) do
		local p = Position(pos.x + off[1], pos.y + off[2], pos.z)
		local tile = Tile(p)
		if tile and tile:getGround() and not tile:hasProperty(CONST_PROP_BLOCKSOLID) and E.inCave(p) and E.placeVomit(p) then
			return string.format("feedingvomit at %d,%d,%d", p.x, p.y, p.z)
		end
	end
	return "feedingvomit: no room"
end)
action("feedingvomitcool", "<s> [other]", function(player, args)
	local p = subject(player, args)
	E.kv(p):set("vomit", os.time() + (tonumber(args and args[2]) or 0))
	return "feedingvomitcool " .. p:getName()
end)
action("feedingclear", "[radius] [other]", function(player, args)
	local pos = subject(player, args):getPosition()
	local r = tonumber(args and args[2]) or E.FG.entrySafe
	local n = 0
	for cid in pairs(E.S.mobs) do
		local m = Creature(cid)
		if m then
			local mp = m:getPosition()
			if mp.z == pos.z and math.max(math.abs(mp.x - pos.x), math.abs(mp.y - pos.y)) <= r then
				E.S.mobs[cid] = nil
				m:remove()
				n = n + 1
			end
		end
	end
	return string.format("feedingclear %d orgers within %d", n, r)
end)
action("feedingcheck", "", function()
	E.S.loop = E.S.loop + 1
	E.checkLoop(E.S.loop)
	return "feedingcheck done"
end)
-- feedingto <spot> [other]: the subject on a cave spot whose tile is only known once the cave is built (a
-- test hook; /event info orcsoberfest lists the fixed areas for /pos)
action("feedingto", "<outside|exit|ladder|hole|feast> [other]", function(player, args)
	local p = subject(player, args)
	local what = args and args[2] or "exit"
	local to = E.S.arrive
	if what == "outside" then
		to = E.P.outside
	elseif what == "feast" then
		to = E.S.feastBack
	elseif what == "ladder" and E.S.ladders and E.S.ladders[1] then
		to = E.walkableNear(E.S.ladders[1])
	elseif what == "hole" and E.S.ladders and E.S.ladders[1] then
		local l = E.S.ladders[1]
		to = E.walkableNear(Position(l.x, l.y, l.z - 1))
	end
	if not to then
		return "feedingto: not built"
	end
	p:teleportTo(to)
	return string.format("feedingto %s %s %d,%d,%d", p:getName(), what, to.x, to.y, to.z)
end)
action("feedingwhere", "[other]", function(player, args)
	local p = subject(player, args)
	local pos = p:getPosition()
	return string.format("feedingwhere %s %d,%d,%d", p:getName(), pos.x, pos.y, pos.z)
end)
