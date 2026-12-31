-- Fork only: the Orcsoberfest's GM test actions for /event (data/scripts/lib/event_actions.lua).
--   /event info orcsoberfest                  the island line, map areas (median x,y,z for /pos), actions
--   /event points orcsoberfest [n]            the GM's festive points (set to n)
--   /event tile orcsoberfest <x,y,z>          the tile's ground and items
--   /event fishroll orcsoberfest on|off|auto  every fishing try catches (on), fails (off) or rolls (auto)
--   /event lotsroll orcsoberfest <1..10000>|auto   the next lots openings roll this number
--   /event xptest orcsoberfest                the demon experience bonus on 1000 exp
-- The stages' actions: orcsoberfest_<stage>.lua next to this file (hammer, whack, sausage, race, rewards,
-- porker, schnitzel, feast, feeding). The event: data-otservbr-global/scripts/annual_events/orcsoberfest/.
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"
local BONUS_ID = "orcsoberfest_bonus"

-- the main file's locals (AnnualEvents.internals.orcsoberfest.main), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.main[key]
	end,
})

local function areas()
	local BOX = E.BOX
	local list = {
		{ name = "tent teleport (Thais)", pos = E.POS.tentTeleport },
		{ name = "island arrival", pos = E.POS.arrival },
		{ name = "pier teleport (back to Thais)", pos = E.POS.pierTeleport },
		{ name = "Xaver", pos = E.POS.xaver },
		{ name = "island (Percht Island box, z1-z10)", box = { from = Position(BOX.fromX, BOX.fromY, BOX.fromZ), to = Position(BOX.toX, BOX.toY, BOX.toZ) } },
	}
	for _, at in ipairs(E.ATTRACTIONS) do
		list[#list + 1] = { name = at.name .. " teleport", pos = at.pos }
	end
	return list
end

EventActions.register(ID, {
	info = function(player)
		local ST = E.ST
		return string.format(
			"active=%s mapLoaded=%s open=%s tent=%s cleared=%d runs=%d bonus=%s points=%d onIsland=%s",
			tostring(EventsScheduler.isActive(ID)),
			tostring(O.mapLoaded()),
			tostring(O.open()),
			tostring(E.findTentTeleport() ~= nil),
			ST.cleared,
			ST.clearedRuns,
			tostring(EventsScheduler.isActive(BONUS_ID)),
			player and O.points(player) or 0,
			tostring(player ~= nil and player:kv():scoped(ID):get("onIsland") == true)
		)
	end,
	areas = areas,
	actions = {
		points = {
			usage = "[n]",
			run = function(player, args)
				if tonumber(args[1]) then
					O.addPoints(player, tonumber(args[1]) - O.points(player), "GM")
				end
				return string.format("festive points: %d", O.points(player))
			end,
		},
		tile = {
			usage = "<x,y,z>",
			run = function(player, args)
				local x, y, z = (args[1] or ""):match("(%d+),(%d+),(%d+)")
				local tile = x and Tile(Position(tonumber(x), tonumber(y), tonumber(z)))
				local ground = tile and tile:getGround()
				local ids = {}
				for _, it in ipairs(tile and tile:getItems() or {}) do
					ids[#ids + 1] = tostring(it:getId())
				end
				return string.format("tile %s: %s items %s", tostring(args[1]), ground and ("ground " .. ground:getId()) or "no ground", #ids > 0 and table.concat(ids, ",") or "-")
			end,
		},
		-- test hook of orcsoberfest_prizes.lua: force every fishing try to catch (on), to fail (off), or roll (auto)
		fishroll = {
			usage = "on|off|auto",
			run = function(player, args)
				local v = (args[1] or "auto"):lower()
				O.fishRoll = v == "on" and function()
					return true
				end or v == "off" and function()
					return false
				end or nil
				return "fishroll " .. v
			end,
		},
		-- test hook of orcsoberfest_prizes.lua: the next lots openings roll this number (1..10000), or "auto"
		lotsroll = {
			usage = "<1..10000>|auto",
			run = function(player, args)
				local n = tonumber(args[1])
				O.lotsRoll = n and function()
					return n
				end or nil
				return "lotsroll " .. (n and tostring(n) or "auto")
			end,
		},
		xptest = {
			usage = "",
			run = function()
				return string.format("xp demon 1000 -> %d, dragon 1000 -> %d", O.demonExpFor("Demon", 1000), O.demonExpFor("Dragon", 1000))
			end,
		},
	},
})
