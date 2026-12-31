-- Stampede: on about one day in seven (rolled at startup) Terrified Elephants roam the strip east of
-- Port Hope, topped up every 20 minutes. The day's roll is kept in the "stampede" KV.
local CHANCE_PERCENT = 15
local MONSTER = "Terrified Elephant"
local COUNT = 16
local AREA_FROM, AREA_TO = Position(32825, 32667, 7), Position(32888, 32675, 7)
local TOP_UP_INTERVAL = 20 * 60 * 1000

local elephants = {}

local function topUp()
	local alive = {}
	for _, id in ipairs(elephants) do
		if Monster(id) then
			alive[#alive + 1] = id
		end
	end
	elephants = alive

	local tries = 0
	while #elephants < COUNT and tries < COUNT * 6 do
		tries = tries + 1
		local position = Position(math.random(AREA_FROM.x, AREA_TO.x), math.random(AREA_FROM.y, AREA_TO.y), AREA_FROM.z)
		local monster = Game.createMonster(MONSTER, position, false, false)
		if monster then
			elephants[#elephants + 1] = monster:getId()
		end
	end
	addEvent(topUp, TOP_UP_INTERVAL)
end

local stampede = GlobalEvent("StampedeMiniWorldChange")

function stampede.onStartup()
	local active = math.random(100) <= CHANCE_PERCENT
	kv:scoped("stampede"):set("active", active)
	if not active then
		logger.info("[World Change] Stampede: not today")
		return true
	end

	logger.info("[World Change] Stampede is active east of Port Hope")
	addEvent(function()
		Game.broadcastMessage("Stampede! The Ape God has stirred up Tiquanda's elephants again!", MESSAGE_EVENT_ADVANCE)
		topUp()
	end, 60 * 1000)
	return true
end

stampede:register()
