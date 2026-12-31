-- New Year ("new_year" in data/json/eventscheduler/events.json): a midnight broadcast on Jan 1 and fireworks over
-- every temple. Ned Nobel (data-otservbr-global/npc/ned_nobel.lua, no world spawn) sells the cheapest
-- Fireworks Rocket (50 gp) north-east of the Ab'Dendriel entrance while the event is on.
local FIREWORKS = { CONST_ME_FIREWORK_YELLOW, CONST_ME_FIREWORK_RED, CONST_ME_FIREWORK_BLUE }

local function fireworks(rounds)
	for _, town in ipairs(Game.getTowns()) do
		local p = town:getTemplePosition()
		for _ = 1, 3 do
			Position(p.x + math.random(-4, 4), p.y + math.random(-4, 4), p.z):sendMagicEffect(FIREWORKS[math.random(#FIREWORKS)])
		end
	end
	if rounds > 1 then
		addEvent(fireworks, 2000, rounds - 1)
	end
end

local function midnight()
	if not EventsScheduler.isActive("new_year") then
		return
	end
	local year = os.date("*t").year
	Game.broadcastMessage(string.format("Happy New Year %d, Tibia!", year), MESSAGE_EVENT_ADVANCE)
	fireworks(150) -- five minutes
end

AnnualEvents.register("new_year", {
	npcs = {
		{ name = "Ned Nobel", pos = { x = 32652, y = 31700, z = 7 } },
	},
	onActive = function(ctx)
		-- the next local midnight that falls inside the window (Jan 1 00:00)
		local now = os.time()
		local t = os.date("*t", now)
		local nextMidnight = os.time({ year = t.year, month = t.month, day = t.day + 1, hour = 0, min = 0, sec = 0 })
		local jan1 = os.date("*t", nextMidnight)
		if jan1.month == 1 and jan1.day == 1 and nextMidnight < ctx.endTs then
			addEvent(midnight, (nextMidnight - now) * 1000)
			logger.info("[New Year] midnight fireworks at {}", os.date("%Y-%m-%d %H:%M", nextMidnight))
		end
	end,
})
