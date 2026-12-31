-- Fork only: the GM test actions of the Orcsoberfest's the rewards
-- (data-otservbr-global/scripts/annual_events/orcsoberfest/orcsoberfest_rewards.lua) for /event
-- (data/scripts/lib/event_actions.lua).
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest
local ID = "orcsoberfest"

-- the stage's locals (AnnualEvents.internals.orcsoberfest.rewards), read when an action runs: the event's
-- files load after this one
local E = setmetatable({}, {
	__index = function(_, key)
		return AnnualEvents.internals.orcsoberfest.rewards[key]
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
-- GM test actions (god), /event <action> orcsoberfest [args]: welcome [<key>|reset] | feastreward |
-- feastclaimreset [all] | rewardstatus | rewardreset | rewardgive <id> (each [other])
-- -----------------------------------------------------------------------------------------
-- "other" as the last argument: the hook works on the nearest other player in view (a gamemaster owns every
-- mount and outfit, so the mount and garb tests need a normal player)
local function subject(player, args)
	if args and args[#args] == "other" then
		table.remove(args)
		local best, bd = nil, nil
		local me = player:getPosition()
		for _, c in ipairs(Game.getSpectators(me, false, true, 8, 8, 6, 6)) do
			local p = c:getPlayer()
			if p and p ~= player then
				local d = me:getDistance(p:getPosition())
				if not bd or d < bd then
					best, bd = p, d
				end
			end
		end
		return best or player
	end
	return player
end
O.subjectOf = subject
action("welcome", "[<key>|reset] [other]", function(player, args)
	player = subject(player, args)
	local key = args and args[2]
	if key == "reset" then
		for _, w in ipairs(E.WELCOME) do
			E.kv(player):scoped("welcome"):remove(w[1])
		end
		return "welcome: reset"
	end
	if key then
		O.welcomeMark(player, key)
	end
	local missing = E.welcomeMissing(player)
	return string.format("welcome: missing=%s achievement=%s", #missing > 0 and table.concat(missing, ",") or "-", player:hasAchievement("Orcsoberfest Welcome") and "yes" or "no")
end)
-- feastclaimreset [all] [other]: forget this edition's feast-garb claim (simulates the next edition); `all` also
-- zeroes the editions count. Was the rewards file's `feastreset`, which the feast stage's own `feastreset` (loaded
-- later) shadowed.
action("feastclaimreset", "[all] [other]", function(player, args)
	player = subject(player, args)
	player:kv():scoped(ID):remove("claim-feast")
	if args and args[2] == "all" then
		E.kv(player):set("editions", 0)
	end
	return "feastclaimreset: editions=" .. tostring(E.kv(player):get("editions") or 0)
end)
action("feastreward", "[other]", function(player, args)
	player = subject(player, args)
	local ok = O.feastReward(player)
	return "feastreward " .. (ok and "given" or "refused") .. ", editions=" .. tostring(E.kv(player):get("editions") or 0)
end)
-- forget this edition's claim (to simulate the next edition)
action("rewardstatus", "[other]", function(player, args)
	player = subject(player, args)
	local mounts = {}
	for id, m in pairs(E.SHEETS) do
		if player:hasMount(m[1]) then
			mounts[#mounts + 1] = m[2]
		end
	end
	table.sort(mounts)
	local garb = player:hasOutfit(E.OUTFIT_MALE, 0) or player:hasOutfit(E.OUTFIT_FEMALE, 0)
	local addons = 0
	for a = 1, 2 do
		if player:hasOutfit(E.OUTFIT_MALE, a) or player:hasOutfit(E.OUTFIT_FEMALE, a) then
			addons = addons + a
		end
	end
	return string.format(
		"rewards: %s mounts=%s barrelroll=%s editions=%d garb=%s addons=%d traditionalist=%s welcome=%s",
		player:getName(),
		#mounts > 0 and table.concat(mounts, ",") or "-",
		player:hasAchievement("Do a Barrel Roll!") and "yes" or "no",
		tonumber(E.kv(player):get("editions")) or 0,
		garb and "yes" or "no",
		addons,
		player:hasAchievement("Traditionalist") and "yes" or "no",
		player:hasAchievement("Orcsoberfest Welcome") and "yes" or "no"
	)
end)
-- take every stage-7 reward away again (test hook): mounts, outfit, achievements, editions, welcome marks
action("rewardreset", "[other]", function(player, args)
	player = subject(player, args)
	for _, m in pairs(E.SHEETS) do
		player:removeMount(m[1])
	end
	player:removeOutfit(E.OUTFIT_MALE)
	player:removeOutfit(E.OUTFIT_FEMALE)
	for _, a in ipairs({ "Do a Barrel Roll!", "Traditionalist", "Orcsoberfest Welcome" }) do
		if player:hasAchievement(a) then
			player:removeAchievement(a)
		end
	end
	E.kv(player):set("editions", 0)
	player:kv():scoped(ID):remove("claim-feast")
	for _, w in ipairs(E.WELCOME) do
		E.kv(player):scoped("welcome"):remove(w[1])
	end
	return "rewardreset: done for " .. player:getName()
end)
-- an item into the subject's bag (test hook): /event rewardgive orcsoberfest <id> [other]
action("rewardgive", "<item id> [other]", function(player, args)
	player = subject(player, args)
	local id = tonumber(args and args[2])
	if not id then
		return "rewardgive: no id"
	end
	player:addItem(id, 1)
	return string.format("rewardgive: %d to %s", id, player:getName())
end)
