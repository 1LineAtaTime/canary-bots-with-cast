-- Fork only: the GM test actions of Nimmersatt's Lair (data-otservbr-global/scripts/annual_events/nimmersatt/nimmersatt.lua) for
-- /event (data/scripts/lib/event_actions.lua).
local ID = "nimmersatt"

-- the event's locals (AnnualEvents.internals.nimmersatt), read when an action runs: the event's file loads after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.nimmersatt[key]
	end,
})

local function box(b)
	return { from = Position(b.x1, b.y1, b.z1), to = Position(b.x2, b.y2, b.z2) }
end

local function infoLine(player)
	local w = E.runningWorld()
	local m = E.wallMonster()
	local mine = "-"
	if player then
		mine = string.format("snowball=%s casts=%d pos=%s", tostring(E.findSnowball(player) ~= nil), E.LIVE.casts or 0, E.fmtPos(player:getPosition()))
	end
	return string.format(
		"active=%s occ=%s result=%d wall=%s brides=%d rabbits=%d rascalio=%s/%s hole=%s built=%s lair=%s %s",
		tostring(EventsScheduler.isActive(ID)),
		AnnualEvents.formatTime(w.occ),
		w.result,
		m and string.format("%d/%d", m:getHealth(), m:getMaxHealth()) or "none",
		#E.aliveList(E.LIVE.brides),
		#E.aliveList(E.LIVE.rabbits),
		E.npcUp("carlin") and "carlin" or "-",
		E.npcUp("island") and "island" or "-",
		E.holeOpen() and "open" or "shut",
		tostring(E.LIVE.built),
		E.lairOpen() and "open" or "closed",
		mine
	)
end

EventActions.register(ID, {
	info = function(player)
		return infoLine(player)
	end,
	areas = function()
		local list = {
			{ name = "Rascalio's pier north of Carlin", pos = E.POS.carlinArrival },
			{ name = "Mifuno's island (Rascalio)", pos = E.POS.islandArrival },
			{ name = "the ice hole", pos = E.POS.hole },
			{ name = "cave arrival", pos = E.POS.caveArrival },
			{ name = "the heap", pos = E.POS.heap },
			{ name = "the lava wall", pos = E.POS.wall },
			{ name = "the lair (chest)", pos = E.POS.lair },
			{ name = "island box", box = box(E.ISLAND_BOX) },
		}
		if #E.caveWalk() > 0 then
			list[#list + 1] = { name = "cave floor", positions = E.caveWalk() }
		end
		return list
	end,
	actions = {
		hp = {
			usage = "<n>",
			run = function(_, args)
				if not tonumber(args[1]) then
					return "usage: hp <n>"
				end
				local w = E.runningWorld()
				local m = E.wallMonster()
				if not m then
					return "no wall"
				end
				local hp = math.max(1, math.min(m:getMaxHealth(), tonumber(args[1])))
				E.LIVE.allowHit = true
				m:addHealth(hp - m:getHealth())
				E.LIVE.allowHit = false
				w.wallHp = m:getHealth()
				E.setWorld(w)
				return string.format("wall %d/%d", m:getHealth(), m:getMaxHealth())
			end,
		},
		reset = {
			run = function()
				local w = E.freshWorld(E.currentOcc())
				E.setWorld(w)
				if EventsScheduler.isActive(ID) then
					E.removeWall()
					E.materialise(w)
				end
				return "reset to the heist"
			end,
		},
		snowball = {
			run = function(player)
				if not player then
					return "needs a player"
				end
				return (not E.findSnowball(player) and E.giveSnowball(player)) and "snowball given" or "no snowball given (already carrying one?)"
			end,
		},
		bride = {
			usage = "<green|red|blue>",
			-- one bride of a colour next to the GM, casting at once
			run = function(player, args)
				local kind = (args[1] or ""):lower()
				if not player or kind == "" then
					return "usage: bride <green|red|blue>"
				end
				local e
				for _, b in ipairs(E.aliveList(E.LIVE.brides)) do
					if b.kind == kind then
						e = b
						break
					end
				end
				local m = e and Monster(e.cid)
				if not m then
					return "no " .. kind .. " bride"
				end
				local pp = player:getPosition()
				m:teleportTo(E.P(pp.x + 1, pp.y, pp.z), true)
				e.next = systemTime() + E.BRIDE_EVERY_MS
				return string.format("%s bride cast on %d player(s)", kind, E.brideCast(e, m))
			end,
		},
		tile = {
			usage = "<x,y,z>",
			run = function(_, args)
				local spec = args[1] or ""
				local x, y, z = spec:match("(%d+),(%d+),(%d+)")
				local tile = x and Tile(E.P(tonumber(x), tonumber(y), tonumber(z)))
				local ids = {}
				for _, it in ipairs(tile and tile:getItems() or {}) do
					ids[#ids + 1] = tostring(it:getId()) .. (it:getActionId() > 0 and ("/aid" .. it:getActionId()) or "")
				end
				local ground = tile and tile:getGround()
				return string.format("tile %s: %s items %s", spec, ground and ("ground " .. ground:getId()) or "no ground", #ids > 0 and table.concat(ids, ",") or "-")
			end,
		},
	},
})
