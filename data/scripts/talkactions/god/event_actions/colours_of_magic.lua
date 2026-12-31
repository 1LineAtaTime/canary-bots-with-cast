-- Fork only: the GM test actions of colours_of_magic for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.colours_of_magic.
local startup = GlobalEvent("EventActions_colours_of_magic")
function startup.onStartup()
	local E = AnnualEvents.internals.colours_of_magic
	local currentOcc = E.currentOcc
	local meOf = E.meOf
	local saveMe = E.saveMe
	local joinedNow = E.joinedNow
	local getWorld = E.getWorld
	local setWorld = E.setWorld
	local runningWorld = E.runningWorld
	local rewardWizard = E.rewardWizard
	local act = E.act
	local ID = E.ID
	local ENVELOPE = E.ENVELOPE
	local LETTER = E.LETTER
	local FULL = E.FULL
	local USED = E.USED
	local WIZARDS = E.WIZARDS
	local CHESS_BOX = E.CHESS_BOX
	local PIECES = E.PIECES
	local STATS = E.STATS

	EventActions.register(ID, {
		aliases = { "colours" },
		info = function(player)
			local w = getWorld()
			local wiz = rewardWizard()
			local r = player and meOf(player) or { points = 0, exchanged = 0, events = 0 }
			return string.format(
				"active=%s occ=%s mark=%s joined=%s wizard=%s points=%d exchanged=%d box=%s events=%d votes orange=%d green=%d violet=%d winner=%s reward=%s until=%s (envelopes=%d marks=%d joins=%d festive=%d this process)",
				tostring(EventsScheduler.isActive(ID)),
				AnnualEvents.formatTime(currentOcc()),
				tostring(r.mark),
				tostring(player and joinedNow(r) or false),
				tostring(r.wizard),
				r.points,
				r.exchanged,
				tostring(r.box == true),
				r.events,
				tonumber(w.orange) or 0,
				tonumber(w.green) or 0,
				tonumber(w.violet) or 0,
				w.winner ~= "" and w.winner or "-",
				tostring(wiz),
				AnnualEvents.formatTime(tonumber(w.rewardUntil) or 0),
				STATS.envelopes,
				STATS.marks,
				STATS.joins,
				STATS.festive
			)
		end,
		actions = {
			botnear = act("<red|yellow|blue|none>", function(player, args)
				-- test aid: every playerbot within 3 tiles of the GM gets the mark (or "none"); if there is
				-- none, one online bot is pulled next to the GM first
				if not args[1] then
					return "usage: /event botnear colours_of_magic <red|yellow|blue|none>"
				end
				local mark = FULL[args[1]] and args[1] or ""
				local here, names = player:getPosition(), {}
				local function near(p)
					local pp = p:getPosition()
					return pp.z == here.z and pp:getDistance(here) <= 3
				end
				local spare
				for _, p in ipairs(Game.getPlayers()) do
					if p:isBotPlayer() and p:getTile() then
						if near(p) then
							names[#names + 1] = p:getName()
							p:kv():scoped(ID):set("botmark", { occ = currentOcc(), mark = mark })
						else
							spare = spare or p
						end
					end
				end
				if #names == 0 and spare then
					local pos = spare:getClosestFreePosition(here, false)
					if pos and pos.x ~= 0 and spare:teleportTo(pos) then
						names[1] = spare:getName()
						spare:kv():scoped(ID):set("botmark", { occ = currentOcc(), mark = mark })
					end
				end
				return #names > 0 and string.format("bots near you marked %s: %s", args[1], table.concat(names, ", ")) or "no bot could be pulled"
			end),
			votes = act("<orange|green|violet> <n>", function(player, args)
				if not (WIZARDS[args[1] or ""] and tonumber(args[2])) then
					return "usage: /event votes colours_of_magic <orange|green|violet> <n>"
				end
				local w = runningWorld()
				w[args[1]] = tonumber(args[2])
				setWorld(w)
				return string.format("votes %s = %d", args[1], w[args[1]])
			end),
			win = act("<orange|green|violet|none>", function(player, args)
				-- test aid: a finished contest won by <colour|none>, rewards for 7 days from now
				local w = getWorld()
				w.winner = WIZARDS[args[1] or ""] and args[1] or ""
				w.endTs, w.rewardUntil = os.time(), os.time() + 7 * 86400
				setWorld(w)
				return "winner set to " .. (w.winner ~= "" and w.winner or "none")
			end),
			points = act("<n>", function(player, args)
				local n = tonumber(args[1])
				if not n then
					return "usage: /event points colours_of_magic <n>"
				end
				local r = meOf(player)
				r.points = n
				saveMe(player, r)
				return "points " .. r.points
			end),
			reset = act("", function(player)
				player:kv():scoped(ID):remove("me")
				local removed = 0
				for _, id in ipairs({ ENVELOPE, LETTER, FULL.red, FULL.yellow, FULL.blue, USED.red, USED.yellow, USED.blue, CHESS_BOX }) do
					local n = player:getItemCount(id)
					if n > 0 and player:removeItem(id, n) then
						removed = removed + n
					end
				end
				for _, p in ipairs(PIECES) do
					local n = player:getItemCount(p[1])
					if n > 0 and player:removeItem(p[1], n) then
						removed = removed + n
					end
				end
				return string.format("your Colours of Magic record was cleared (%d event items removed)", removed)
			end),
		},
	})
	return true
end
startup:register()
