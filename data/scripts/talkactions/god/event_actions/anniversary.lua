-- Fork only: the GM test actions of anniversary for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.anniversary.
local startup = GlobalEvent("EventActions_anniversary")
function startup.onStartup()
	local E = AnnualEvents.internals.anniversary
	local state = E.state
	local saveState = E.saveState
	local startParty = E.startParty
	local stopParty = E.stopParty
	local infoLine = E.infoLine
	local ID = E.ID
	local TABLE_POS = E.TABLE_POS
	local RAGS_NEEDED = E.RAGS_NEEDED
	local THAIS_PIER = E.THAIS_PIER
	local ISLANDS = E.ISLANDS
	local SPOTS = E.SPOTS

	EventActions.register(ID, {
		info = infoLine,
		areas = {
			{ name = "sewing table (Thais)", pos = TABLE_POS },
			{ name = "Kendra's Thais pier", pos = THAIS_PIER },
			{ name = "pinata spots", positions = SPOTS },
			{ name = "Vigintia + Nostalgia", box = ISLANDS },
		},
		actions = {
			rags = {
				usage = "<n>",
				run = function(player, args)
					local n = tonumber(args[1])
					if not n then
						return "usage: /event rags anniversary <n>"
					end
					local w = state()
					w.rags = math.max(0, math.min(RAGS_NEEDED - 1, n))
					saveState(w)
					return string.format("rags set to %d/%d", w.rags, RAGS_NEEDED)
				end,
			},
			party = {
				usage = "[minutes]",
				run = function(player, args)
					if not EventsScheduler.isActive(ID) then
						return "anniversary is not active (/event start anniversary first)"
					end
					startParty(math.floor((tonumber(args[1]) or 60) * 60), "GM " .. (player and player:getName() or "selftest"))
					return "party time started"
				end,
			},
			partystop = {
				run = function()
					stopParty()
					return "party time stopped"
				end,
			},
		},
	})
	return true
end
startup:register()
