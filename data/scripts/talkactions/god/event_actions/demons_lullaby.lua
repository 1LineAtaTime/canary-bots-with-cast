-- Fork only: the GM test actions of demons_lullaby for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.demons_lullaby.
local startup = GlobalEvent("EventActions_demons_lullaby")
function startup.onStartup()
	local E = AnnualEvents.internals.demons_lullaby
	local babyOf = E.babyOf
	local saveBaby = E.saveBaby
	local getWorld = E.getWorld
	local setWorld = E.setWorld
	local runningWorld = E.runningWorld
	local rewardActive = E.rewardActive
	local attentive = E.attentive
	local act = E.act
	local ID = E.ID
	local INFANTS = E.INFANTS
	local WISHES_NEEDED = E.WISHES_NEEDED
	local WORLD_GOAL = E.WORLD_GOAL
	local MOTHER_POS = E.MOTHER_POS
	local WISHES = E.WISHES
	local WISH_BY_KEY = E.WISH_BY_KEY
	local STATS = E.STATS
	local TUNE = E.TUNE

	EventActions.register(ID, {
		aliases = { "lullaby" },
		info = function(player)
			local w = getWorld()
			local rec = player and babyOf(player) or {}
			local wish = WISHES[rec.wish]
			return string.format(
				"active=%s occ=%s got=%s returned=%s points=%d/%d wish=%s left=%d attentive=%s sleepLeft=%ds world=%d/%d result=%s reward=%s exp=%s (given=%d wishes=%d returned=%d this process)",
				tostring(EventsScheduler.isActive(ID)),
				AnnualEvents.formatTime(tonumber(rec.occ) or 0),
				tostring(rec.got),
				tostring(rec.returned),
				tonumber(rec.points) or 0,
				WISHES_NEEDED,
				wish and wish.key or "-",
				tonumber(rec.left) or 0,
				tostring(player and attentive(rec) or false),
				math.max(0, (tonumber(rec.sleepUntil) or 0) - os.time()),
				tonumber(w.returned) or 0,
				WORLD_GOAL,
				tostring(w.result),
				AnnualEvents.formatTime(tonumber(w.rewardUntil) or 0),
				tostring((rewardActive())),
				STATS.given,
				STATS.wishes,
				STATS.returned
			)
		end,
		areas = {
			{ name = "the Demon Mother", pos = MOTHER_POS },
		},
		actions = {
			wish = act("<key|n>", function(player, args)
				local w = WISH_BY_KEY[args[1] or ""] or WISHES[tonumber(args[1]) or 0]
				if not w then
					return "unknown wish"
				end
				local rec = babyOf(player)
				rec.wish, rec.left, rec.attentiveUntil = w.index, 0, 0
				saveBaby(player, rec)
				return "wish set to " .. w.key .. " (use the infant to hear it)"
			end),
			-- test hook: another character's wish (a bot's), e.g. `/event wishfor demons_lullaby ship Some Bot`
			wishfor = act("<key|n> <player>", function(player, args)
				local w = WISH_BY_KEY[args[1] or ""] or WISHES[tonumber(args[1]) or 0]
				local name = table.concat(args, " ", 2):trim()
				local target = name ~= "" and Player(name) or nil
				if not w or not target then
					return "usage: /event wishfor demons_lullaby <key|n> <player>"
				end
				local rec = babyOf(target)
				rec.wish, rec.left, rec.attentiveUntil, rec.sleepUntil = w.index, 0, 0, 0
				saveBaby(target, rec)
				return string.format("%s's infant now wishes %s", target:getName(), w.key)
			end),
			-- test tunable: the sleep after a wish, in seconds, until restart (official: 72000)
			sleep = act("<secs>", function(player, args)
				local n = tonumber(args[1])
				if not n or n < 0 then
					return "usage: /event sleep demons_lullaby <secs>"
				end
				TUNE.sleepSecs = math.floor(n)
				logger.info("[Annual Events] demons_lullaby: sleep after a wish set to {} s (test tunable, official {})", TUNE.sleepSecs, E.SLEEP_SECS)
				return string.format("sleep after a wish = %d s until restart (official %d)", TUNE.sleepSecs, E.SLEEP_SECS)
			end),
			left = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event left demons_lullaby <n>"
				end
				local rec = babyOf(player)
				rec.left = n
				saveBaby(player, rec)
				return "left set to " .. rec.left
			end),
			wake = act("", function(player)
				local rec = babyOf(player)
				rec.sleepUntil = 0
				saveBaby(player, rec)
				return "your infant can be woken now"
			end),
			returned = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event returned demons_lullaby <n>"
				end
				local w = runningWorld()
				w.returned = n
				setWorld(w)
				return "world returned set to " .. w.returned
			end),
			reset = act("", function(player)
				player:kv():scoped(ID):remove("baby")
				local removed = 0
				for id in pairs(INFANTS) do
					local it = player:getItemById(id, true)
					while it do
						it:remove()
						removed = removed + 1
						it = player:getItemById(id, true)
					end
				end
				return string.format("your Demon's Lullaby record was cleared (%d carried infant(s) removed)", removed)
			end),
		},
	})
	return true
end
startup:register()
