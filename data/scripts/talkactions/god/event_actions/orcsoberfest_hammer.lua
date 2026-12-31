-- Fork only: the GM test actions of the Orcsoberfest's Hammerschlagen
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_hammer.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.hammer), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.hammer[key]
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

-- GM test actions (god), /event <action> orcsoberfest: superdrunk | hammerreset
action("superdrunk", "", function(player)
	O.makeSuperdrunk(player)
	return "superdrunk for " .. E.H.superSeconds .. " s"
end)
action("hammerreset", "", function(player)
	local k = E.kv(player)
	k:set("round", 0)
	k:set("cooldown", 0)
	return "hammerschlagen round and cooldown reset"
end)
