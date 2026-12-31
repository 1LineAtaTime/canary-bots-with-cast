-- Fork only: Rise of Devovorga's GM test actions for /event (data/scripts/lib/event_actions.lua).
--   /event info devovorga                       the world state line, map areas (median x,y,z for /pos), actions
--   /event wake|rumble|stage3|cocoon|reset devovorga
--   /event kill devovorga [all|<role>|<name>]   GM damage, so the GM counts as a contributor
--   /event result devovorga <0|1|2>             0 running, 1 WON, 2 LOST
--   /event eligible devovorga [0|1]             0 also empties the chest claims
--   /event tile devovorga <x,y,z>               the tile's ground and items
--   /event xptest devovorga                     the +15 % experience on extra-dimensional creatures
-- Bot players: data/scripts/bot_events/devovorga.lua.

local ID = "devovorga"

local function gmKill(player, what)
	local E = AnnualEvents.internals[ID]
	what = (what or ""):lower()
	local n = 0
	for _, role in ipairs(E.ROLES) do
		for _, cid in ipairs(E.LIVE.roles[role] or {}) do
			local m = Monster(cid)
			if m and (what == "all" or m:getName():lower():find(what, 1, true)) and role ~= "invincible" and role ~= "cocoon" then
				-- damage from the GM, so the damage map counts it as a contribution
				local hp = m:getHealth()
				for _ = 1, 20 do
					if not Monster(cid) then
						break
					end
					doTargetCombatHealth(player, m, COMBAT_HOLYDAMAGE, -hp * 2, -hp * 2, CONST_ME_HOLYDAMAGE)
				end
				n = n + 1
			end
		end
	end
	return n
end

local function tileText(spec)
	local x, y, z = (spec or ""):match("(%d+),(%d+),(%d+)")
	local tile = x and Tile(Position(tonumber(x), tonumber(y), tonumber(z)))
	local ids = {}
	for _, it in ipairs(tile and tile:getItems() or {}) do
		ids[#ids + 1] = tostring(it:getId())
	end
	local ground = tile and tile:getGround()
	return string.format("tile %s: %s items %s", spec, ground and ("ground " .. ground:getId()) or "no ground", #ids > 0 and table.concat(ids, ",") or "-")
end

local function box(b)
	return { from = Position(b.x1, b.y1, b.z1 or b.z), to = Position(b.x2, b.y2, b.z2 or b.z) }
end

EventActions.register(ID, {
	info = function(player)
		local D = Devovorga
		local E = AnnualEvents.internals[ID]
		local fmtTs = AnnualEvents.formatTime
		local w = E.runningWorld()
		local counts = {}
		for _, r in ipairs(E.ROLES) do
			counts[#counts + 1] = r .. "=" .. E.alive(r)
		end
		local exit = Tile(D.POS.exit)
		return string.format(
			"active=%s occ=%s stage=%s result=%d reward=%s until=%s eligible=%s girl=%s overlay=%s exit=%s %s",
			tostring(EventsScheduler.isActive(ID)),
			fmtTs(w.occ),
			E.stageText(w),
			w.result,
			tostring(D.rewardActive()),
			fmtTs(tonumber(w.rewardUntil) or 0),
			player and tostring(D.isEligible(player)) or "-",
			tostring(E.LIVE.girl ~= nil and Npc(E.LIVE.girl) ~= nil),
			tostring(D.mapLoaded()),
			tostring(exit ~= nil and exit:getItemById(E.EXIT_ITEM) ~= nil),
			table.concat(counts, " ")
		)
	end,
	areas = function()
		local D = Devovorga
		local E = AnnualEvents.internals[ID]
		local list = {
			{ name = "Vengoth gate", pos = D.POS.vengothGate },
			{ name = "Devovorga's chamber", box = box(E.CHAMBER) },
			{ name = "Vengoth lair + reward rooms", box = box(E.LAIR_BOX) },
			{ name = "reward room", pos = D.POS.rewardA },
		}
		for _, inc in ipairs(D.INC) do
			list[#list + 1] = { name = inc.boss .. " portal (" .. inc.key .. ")", pos = inc.portal }
			list[#list + 1] = { name = inc.boss .. " lair", box = box({ x1 = inc.box[1], y1 = inc.box[2], x2 = inc.box[3], y2 = inc.box[4], z = inc.box[5] }) }
		end
		return list
	end,
	actions = {
		wake = {
			run = function()
				local E = AnnualEvents.internals[ID]
				local w = E.runningWorld()
				return Devovorga.wake(w, "GM") and "awake" or ("not in stage 1: " .. E.stageText(w))
			end,
		},
		rumble = {
			run = function()
				local E = AnnualEvents.internals[ID]
				local w = E.runningWorld()
				return Devovorga.rumble(w, "GM") and "rumbled" or ("no rumble: " .. E.stageText(w))
			end,
		},
		kill = {
			usage = "[all|<role>|<name>]",
			run = function(player, args, rest)
				return string.format("killed %d (%s)", gmKill(player, rest ~= "" and rest or "all"), rest)
			end,
		},
		stage3 = {
			run = function()
				local E = AnnualEvents.internals[ID]
				local w = E.runningWorld()
				w.stage, w.s2done, w.s3At = 2, true, os.time()
				E.setWorld(w)
				E.startStage3(w, "GM")
				return "stage 3: " .. E.stageText(E.getWorld())
			end,
		},
		cocoon = {
			run = function()
				local E = AnnualEvents.internals[ID]
				local w = E.runningWorld()
				if w.stage == 3 and w.sub == "cocoonWait" then
					E.cocoonPhase(w, "GM")
					return "cocoon"
				end
				return "not waiting for the cocoon: " .. E.stageText(w)
			end,
		},
		reset = {
			run = function()
				local E = AnnualEvents.internals[ID]
				local w = E.freshWorld(E.currentOcc())
				E.setWorld(w)
				if EventsScheduler.isActive(ID) then
					E.materialise(w)
				end
				return "reset to stage 1"
			end,
		},
		result = {
			usage = "<0|1|2>",
			run = function(player, args)
				local E = AnnualEvents.internals[ID]
				local w = E.runningWorld()
				local n = tonumber(args[1])
				if not n then
					return "usage: /event result devovorga <0|1|2>"
				end
				w.result = n
				if w.result == 1 then
					w.rewardUntil = E.rewardEnd()
				end
				E.setWorld(w)
				return "result " .. w.result
			end,
		},
		eligible = {
			usage = "[0|1]",
			run = function(player, args)
				local D = Devovorga
				local E = AnnualEvents.internals[ID]
				local store = player:kv():scoped(ID)
				if args[1] == "0" then
					store:remove("eligible")
					for _, r in ipairs(E.REWARD_CHESTS) do
						store:remove("chest-" .. r.key)
					end
				elseif args[1] == "1" then
					store:set("eligible", E.getWorld().occ)
				end
				return "eligible=" .. tostring(D.isEligible(player))
			end,
		},
		tile = {
			usage = "<x,y,z>",
			run = function(player, args)
				return tileText(args[1])
			end,
		},
		xptest = {
			run = function()
				local function fake(race)
					return {
						getMonster = function(self)
							return {
								getType = function()
									return {
										Bestiaryrace = function()
											return race
										end,
									}
								end,
							}
						end,
					}
				end
				return string.format("xp extra-dimensional 1000 -> %d, demon 1000 -> %d", Devovorga.expFor(fake(BESTY_RACE_EXTRA_DIMENSIONAL), 1000), Devovorga.expFor(fake(BESTY_RACE_DEMON), 1000))
			end,
		},
	},
})
