-- Fork only: the Percht Queen's GM test actions for /event (data/scripts/lib/event_actions.lua).
--   /event info winterlight [player]                 the quest status line, areas, actions
--   /event perchtitems|perchtcooldown|perchtdisguise winterlight [player]
--   /event perchttune winterlight <key> <n>          TUNE keys, e.g. branchesPerFire (resets at restart)
-- The player is the GM, or the one named after the event. "percht" works in place of "winterlight".

local function who(player, rest)
	rest = (rest or ""):gsub("^[%s,]+", ""):gsub("[%s,]+$", "")
	if rest ~= "" then
		return Player(rest)
	end
	return player
end

local function forPlayer(usage, fn)
	return {
		usage = usage,
		run = function(player, args, rest)
			local target = who(player, rest)
			if not target then
				return "no such player online"
			end
			return fn(target)
		end,
	}
end

local function pkv(player)
	return player:kv():scoped(PerchtQueen.KV_SCOPE)
end

EventActions.register("winterlight", {
	aliases = { "percht" },
	info = function(player, args, rest)
		local PQ = PerchtQueen
		local t = who(player, rest)
		if not t then
			return "percht: no such player online"
		end
		local f, TUNE = PQ.fight, PQ.TUNE
		local o = PQ.occ()
		local claimed = o ~= 0 and pkv(t):get("participation") == o
		return string.format(
			"percht %s: island=%s occ=%d disguise=%s years=%d claimed=%s | fight=%s%s",
			t:getName(),
			tostring(PQ.islandLoaded()),
			o,
			tostring(PQ.hasDisguise(t)),
			PQ.years(t),
			tostring(claimed),
			tostring(f ~= nil),
			f and string.format(" branches=%d/%d thaw=%d/%d thawed=%s fires=%d minions=%d", f.branches, TUNE.branchesPerFire, f.thaw, TUNE.firesToThaw, tostring(f.thawed), #f.fires, #f.minions) or ""
		)
	end,
	areas = function()
		local PQ = PerchtQueen
		return {
			{ name = "Percht Island", box = { from = PQ.ISLAND.from, to = Position(PQ.ISLAND.to.x, PQ.ISLAND.to.y, PQ.ISLAND.from.z) } },
			{ name = "disguise teleport", pos = PQ.POS.disguiseTeleport },
			{ name = "lever room", pos = PQ.POS.leverRoomEntry },
			{ name = "bonfire room", box = PQ.BONFIRE_ROOM },
			{ name = "Percht Queen arena", box = PQ.ARENA },
		}
	end,
	actions = {
		perchtitems = forPlayer("[player]", function(t)
			local ITEM = PerchtQueen.ITEM
			for _, id in ipairs({ ITEM.twigArms, ITEM.brokenBell, ITEM.perchtHorns }) do
				t:addItem(id, 1)
			end
			return "added twig arms, broken bell, percht horns to " .. t:getName()
		end),
		perchtdisguise = forPlayer("[player]", function(t)
			pkv(t):remove("disguise")
			return "disguise cleared for " .. t:getName()
		end),
		perchtcooldown = forPlayer("[player]", function(t)
			t:setBossCooldown("The Percht Queen", 0)
			pkv(t):remove("snowman")
			return "boss and snowman cooldowns cleared for " .. t:getName()
		end),
		perchttune = {
			usage = "<key> <n>",
			run = function(player, args)
				local TUNE = PerchtQueen.TUNE
				local key, n = args[1], tonumber(args[2] or "")
				if not key or TUNE[key] == nil or not n then
					return "tune keys: branchesPerFire, firesToThaw, carrotChance, snowmanChance, snowmanCooldown, coldAfter, beamEvery, maxMinions, minionHit"
				end
				TUNE[key] = n
				return string.format("TUNE.%s = %s", key, tostring(n))
			end,
		},
	},
})
