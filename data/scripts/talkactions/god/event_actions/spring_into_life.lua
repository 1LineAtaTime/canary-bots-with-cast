-- Fork only: the GM test actions of spring_into_life for /event (data/scripts/lib/event_actions.lua).
-- Registered at startup, once the event file has exported AnnualEvents.internals.spring_into_life.
local startup = GlobalEvent("EventActions_spring_into_life")
function startup.onStartup()
	local E = AnnualEvents.internals.spring_into_life
	local posOf = E.posOf
	local occ = E.occ
	local foundOf = E.foundOf
	local ID = E.ID
	local HIDDEN_NEST = E.HIDDEN_NEST
	local NEST_AID = E.NEST_AID
	local NESTS = E.NESTS
	local S = E.S

	EventActions.register(ID, {
		aliases = { "springlife" },
		info = function(player)
			local up = 0
			for _, n in ipairs(NESTS) do
				local tile = Tile(posOf(n))
				local item = tile and tile:getItemById(HIDDEN_NEST)
				if item and item:getActionId() == NEST_AID then
					up = up + 1
				end
			end
			local o, mine = occ(), 0
			if player then
				local found
				o, found = foundOf(player)
				_, mine = found:gsub("1", "")
			end
			return string.format("active=%s occ=%s nestsOnMap=%d/%d yourNests=%d nestsUsed=%d eggsDropped=%d (this process)", tostring(EventsScheduler.isActive(ID)), AnnualEvents.formatTime(o), up, #NESTS, mine, S.stats.nests, S.stats.eggs)
		end,
		areas = function()
			-- one area per town (the nest name's prefix before the colon)
			local byTown, order = {}, {}
			for _, n in ipairs(NESTS) do
				local town = tostring(n[4] or "?"):match("^([^:]+)") or "?"
				if not byTown[town] then
					byTown[town] = {}
					order[#order + 1] = town
				end
				table.insert(byTown[town], { n[1], n[2], n[3] })
			end
			local list = {}
			for _, town in ipairs(order) do
				list[#list + 1] = { name = "hidden nests " .. town, positions = byTown[town] }
			end
			return list
		end,
		actions = {
			nestsreset = {
				run = function(player)
					player:kv():scoped(ID):remove("nests")
					return "your hidden-nest record was cleared"
				end,
			},
		},
	})
	return true
end
startup:register()
