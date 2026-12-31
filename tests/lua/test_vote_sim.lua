-- Tests for the simulated bot votes (data/scripts/bot_events/vote_sim.lua).
-- Run from the repository root with: luajit tests/lua/test_vote_sim.lua
-- Runs the real simulator together with the real voting and event scripts against a simulated clock, KV store, event
-- schedule and config: no C++ build, running server or database is needed.
local realOs, realRandom, load = os, math.random, loadstring or load
local MINUTE, HOUR, DAY = 60, 3600, 86400
local failed, passed = 0, 0

local SCRIPTS = {
	-- load order of the server: data-otservbr-global/lib, data/scripts, data-otservbr-global/scripts
	"data-otservbr-global/lib/quests/oramond_voting.lua",
	"data-otservbr-global/lib/others/annual_events.lua",
	"data/scripts/bot_events/vote_sim.lua",
	"data-otservbr-global/scripts/quests/oramond/rathleton_voting/globalevent_count.lua",
	"data-otservbr-global/scripts/annual_events/colours_of_magic/colours_of_magic.lua",
	"data-otservbr-global/scripts/annual_events/bewitched/bewitched.lua",
	"data-otservbr-global/scripts/annual_events/demons_lullaby/demons_lullaby.lua",
	"data-otservbr-global/scripts/annual_events/autumn_vintage/autumn_vintage.lua",
	"data-otservbr-global/scripts/annual_events/anniversary/anniversary.lua",
}
local compiled = {}
for _, path in ipairs(SCRIPTS) do
	local file = assert(io.open(path, "rb"), path)
	compiled[path] = assert(load(file:read("*a"), "@" .. path))
	file:close()
end

-- the defaults of config.lua.dist, read from the file itself
local defaults = {}
do
	local file = assert(io.open("config.lua.dist", "rb"))
	for name, value in file:read("*a"):gmatch("\n(botVotes%w+) = ([^\r\n]*)") do
		defaults[name] = value:match('^"([^"]*)"') or value:match("^(%S+)")
	end
	file:close()
end
local keyNames = {}
do
	local file = assert(io.open("src/config/bot_config_keys.hpp", "rb"))
	for enum, name in file:read("*a"):gmatch('%((BOT_VOTES_[%u_]+),%s*"(botVotes%w+)"') do
		keyNames[enum] = name
	end
	file:close()
end

local REWARD_DAYS = { colours_of_magic = 7, bewitched = 10, demons_lullaby = 7, autumn_vintage = 7, anniversary = 0 }

-- A thing of the game that accepts every call: enough for the parts of the event scripts that need a map.
local anything = setmetatable({}, { __index = function() return function() end end })
local function register(list)
	return function(name)
		local event = setmetatable({ name = name }, { __index = function() return function() end end })
		if list then
			list[#list + 1] = event
		end
		return event
	end
end

-- A world: the clock and the KV store live on, start() and stop() are the server's.
-- options: config (botVotes* values), events ({ [id] = { { start, end }, ... } }), now, reversed (order of the startup events)
local function World(options)
	local w = { now = options.now or realOs.time({ year = 2026, month = 12, day = 25, hour = 12 }), kv = {}, writes = {}, logs = {}, broadcasts = {}, on = false, config = {} }
	for name, value in pairs(defaults) do
		w.config[name] = value
	end
	-- "only": every other poll is off
	if options.only then
		for name in pairs(w.config) do
			if name:find("Chance$") and name ~= options.only then
				w.config[name] = "0"
			end
		end
	end
	for name, value in pairs(options.config or {}) do
		w.config[name] = value
	end
	w.events = options.events or {}

	local function copy(value)
		if type(value) ~= "table" then
			return value
		end
		local result = {}
		for k, v in pairs(value) do
			result[k] = copy(v)
		end
		return result
	end
	local Scope = {}
	Scope.__index = Scope
	function Scope.scoped(a, b) -- kv.scoped(x) and scope:scoped(x)
		return setmetatable({ path = (b and a.path or "") .. (b or a) .. "." }, Scope)
	end
	function Scope:get(key) return copy(w.kv[self.path .. key]) end
	function Scope:set(key, value)
		w.kv[self.path .. key] = copy(value)
		w.writes[self.path .. key] = (w.writes[self.path .. key] or 0) + 1
		w.writeCount = (w.writeCount or 0) + 1
	end
	function Scope:remove(key)
		w.kv[self.path .. key] = nil
		w.writeCount = (w.writeCount or 0) + 1
	end

	local function windowsOf(id, at)
		local result = { active = false, enabled = true, id = id, name = id }
		for _, e in ipairs(w.events[id] or {}) do
			local window = { startTime = e[1], endTime = e[2], rewardUntil = e[2] + REWARD_DAYS[id] * DAY }
			if at >= e[1] and at <= e[2] then
				result.current, result.active = window, true
			elseif at > e[2] and (not result.last or e[2] > result.last.endTime) then
				result.last = window
			elseif at < e[1] and (not result.next or e[1] < result.next.startTime) then
				result.next = window
			end
		end
		local window = result.current or (result.last and at <= result.last.rewardUntil and result.last) or result.next
		if not window then
			return nil
		end
		result.startTime, result.endTime, result.rewardUntil = window.startTime, window.endTime, window.rewardUntil
		return result
	end

	function w.start()
		assert(not w.on)
		w.on, w.timers, w.startups, w.thinks = true, {}, {}, {}
		os = setmetatable({ time = function(t) return t and realOs.time(t) or w.now end, date = function(f, t) return realOs.date(f, t or w.now) end }, { __index = realOs })
		kv = setmetatable({ path = "" }, Scope)
		logger = {
			info = function(text, ...)
				local args, i = { ... }, 0
				w.logs[#w.logs + 1] = (text:gsub("{}", function() i = i + 1; return tostring(args[i]) end))
			end,
		}
		logger.debug = logger.info
		BotLog = logger
		logger.warn = function(text, ...) logger.info("WARN " .. text, ...) end
		logger.error = function(text, ...) logger.info("ERROR " .. text, ...) end
		configKeys, configManager = { GLOBAL_SERVER_SAVE_TIME = "save" }, {}
		for enum, name in pairs(keyNames) do configKeys[enum] = name end
		configManager.getString = function(key) return key == "save" and "06:00:00" or w.config[key] or "" end
		configManager.getBoolean = function(key) return w.config[key] == "true" end
		EventsScheduler = { getEvent = function(id) return windowsOf(id, w.now) end, isActive = function(id) local e = windowsOf(id, w.now); return e ~= nil and e.active end }
		GetLastServerSave = function(at)
			local t = realOs.date("*t", at or w.now)
			local save = realOs.time({ year = t.year, month = t.month, day = t.day, hour = 6 })
			return save > (at or w.now) and realOs.time({ year = t.year, month = t.month, day = t.day - 1, hour = 6 }) or save
		end
		addEvent = function(f, ms, ...) w.timers[#w.timers + 1] = { at = w.now + ms / 1000, f = f, args = { ... } } end
		Game = {
			broadcastMessage = function(text) w.broadcasts[#w.broadcasts + 1] = text end,
			getSpectators = function() return {} end, getPlayers = function() error("the simulator looked at players") end,
			createMonster = function() return { getId = function() return 1 end, getPosition = function() return anything end } end, createItem = function() return anything end, createNpc = function() return nil end,
		}
		Position = function(x, y, z) return setmetatable({ x = x, y = y, z = z }, { __index = anything }) end
		Tile = function() return nil end
		Monster, Creature, Player, Npc = Tile, Tile, Tile, Tile
		ItemType = function(id) return { getName = function() return "item " .. id end, getPluralName = function() return "items " .. id end } end
		Condition = function() return anything end
		Action, MoveEvent, CreatureEvent, EventCallback, TalkAction = register(), register(), register(), register(), register()
		GlobalEvent = function(name)
			local event = register()(name)
			event.interval = function(_, ms) event.every = ms end
			event.register = function()
				if rawget(event, "onStartup") then w.startups[#w.startups + 1] = event end
				if rawget(event, "onThink") then event.nextAt = w.now + event.every / 1000; w.thinks[#w.thinks + 1] = event end
			end
			return event
		end
		table.contains = function(list, value) for _, v in ipairs(list) do if v == value then return true end end return false end
		Storage = { Quest = { U10_50 = { OramondQuest = { VotingPoints = 1 } } }, HeroRathleton = { VotesCasted = 2, Rank = 3 } }
		EventCommands = {}
		AnnualEvents, OramondVoting, BotVotes, AutumnVintage, Bewitched, DemonsLullaby, ColoursOfMagic, Anniversary = nil
		ANNIVERSARY_STATE, BEWITCHED_RAID, AUTUMN_VINTAGE_VAT, BEWITCHED_STATS, COLOURS_STATS, DEMONS_LULLABY_STATS, AUTUMN_VINTAGE_STATS = nil
		setmetatable(_G, { __index = function(_, name) -- the server's constants
			for _, prefix in ipairs({ "MESSAGE_", "CONST_ME_", "CONDITION_", "TALKTYPE_", "RETURNVALUE_", "TILESTATE_", "FLUID_" }) do
				if name:sub(1, #prefix) == prefix then return 0 end
			end
		end })
		for _, path in ipairs(SCRIPTS) do compiled[path]() end
		table.sort(w.startups, function(a, b) if options.reversed then return a.name > b.name end return a.name < b.name end)
		for _, event in ipairs(w.startups) do event.onStartup() end
	end

	function w.stop() w.on = false; w.timers, w.thinks = {}, {} end

	-- lets the time pass, the server is on or off
	function w.pass(seconds)
		local to = w.now + seconds
		if not w.on then w.now = to return end
		while w.now < to do
			w.now = math.min(to, w.now + 30)
			local timers = w.timers
			w.timers = {}
			for _, t in ipairs(timers) do
				if t.at <= w.now then t.f(unpack(t.args)) else w.timers[#w.timers + 1] = t end
			end
			for _, event in ipairs(w.thinks) do
				if w.now >= event.nextAt then event.nextAt = event.nextAt + event.every / 1000; event.onThink() end
			end
			if realOs.date("%H:%M", w.now) == "06:01" and realOs.date("%H:%M", w.now - 30) ~= "06:01" and not options.noCount then OramondVoting.update() end
		end
	end

	function w.reload() w.on = true end
	function w.count(text) local n = 0; for _, line in ipairs(w.logs) do if line:find(text, 1, true) then n = n + 1 end end return n end
	function w.last(text) for i = #w.logs, 1, -1 do if w.logs[i]:find(text, 1, true) then return w.logs[i] end end end
	-- the open Oramond tally: total, votes by "topic.option"
	function w.oramond()
		local total, votes = 0, {}
		for key, n in pairs(w.kv) do
			local option = key:match("^oramond%-voting%.tally%.(.+)$")
			if option then votes[option] = n; total = total + n end
		end
		return total, votes
	end
	function w.world(id) return w.kv[id .. ".world"] or {} end
	return w
end

local function test(name, body)
	math.randomseed(20261225)
	local ok, err = xpcall(body, function(e) return debug.traceback(tostring(e), 2) end)
	os = realOs
	if ok then passed = passed + 1 else failed = failed + 1 end
	print((ok and "ok    " or "FAIL  ") .. name .. (type(ok and err) == "string" and " -- " .. err or "") .. (ok and "" or ": " .. tostring(err)))
end
local function equal(what, value, wanted)
	if value ~= wanted then error(string.format("%s is %s, not %s", what, tostring(value), tostring(wanted)), 2) end
end
local function between(what, value, low, high)
	if not value or value < low or value > high then error(string.format("%s is %s, not in %s..%s", what, tostring(value), tostring(low), tostring(high)), 2) end
end
local function noErrors(w)
	equal("errors in the log", w.last("ERROR"), nil)
end

local ANCHOR = realOs.time({ year = 2021, month = 7, day = 19, hour = 6 })
local PERIOD = 14 * DAY
local PERIOD_START = realOs.time({ year = 2026, month = 12, day = 14, hour = 6 }) -- a counting day: 2021-07-19 + 141 * 14 days
assert(math.floor((PERIOD_START - ANCHOR) / DAY + 0.5) == 141 * 14)

-- starts a server whose clocks are known, at `now`
local function running(options)
	local w = World(options)
	w.start()
	w.pass(MINUTE)
	return w
end

test("the keys of config.lua.dist are the keys of the C++ table", function()
	local n = 0
	for _, name in pairs(keyNames) do
		n = n + 1
		if defaults[name] == nil then error(name .. " is missing in config.lua.dist") end
	end
	local m = 0
	for _ in pairs(defaults) do m = m + 1 end
	equal("keys in the table", n, 13)
	equal("keys in config.lua.dist", m, 13)
end)

test("Oramond, server always on: 20 periods with about 302 votes each", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + 3 * HOUR })
	local sum, low, high = 0, 1e9, 0
	for _ = 1, 20 do
		w.pass(PERIOD - 6 * HOUR)
		local total = w.oramond()
		sum, low, high = sum + total, math.min(low, total), math.max(high, total)
		w.pass(6 * HOUR)
	end
	between("mean votes per period", sum / 20, 288, 312) -- 299 expected 3 hours before the end, sd of the mean 3.9
	between("fewest", low, 230, 302)
	between("most", high, 302, 375)
	noErrors(w)
	return string.format("mean %.1f, %d to %d", sum / 20, low, high)
end)

test("Oramond, server on 3 hours a day: the same number of votes", function()
	local w = World({ only = "botVotesOramondChance", now = PERIOD_START + HOUR })
	local sum, periods = 0, 0
	for _ = 1, 40 * 14 do
		w.start()
		w.pass(3 * HOUR)
		w.stop()
		w.pass(21 * HOUR)
	end
	for i, line in ipairs(w.logs) do
		local votes = line:match("options=(%S+)")
		if votes then for n in votes:gmatch(":(%d+)") do sum = sum + n end end
	end
	periods = 40
	between("mean votes per period", sum / periods, 292, 312)
	noErrors(w)
	return string.format("mean %.1f of 40 periods", sum / periods)
end)

test("option chances: topics 40/30/20/10, options equal, over 100000 votes", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR })
	w.logs = {}
	BotVotes.command("cast oramond 100000")
	local total, votes = w.oramond()
	equal("votes", total, 100000 + 0)
	local worst = 0
	for topic, share in pairs({ shortcut = 40, dungeon = 30, boss = 20, raid = 10 }) do
		local n = 0
		for option, count in pairs(votes) do
			if option:find("^" .. topic) then
				n = n + count
				worst = math.max(worst, math.abs(count / 1000 - share / 3))
				between(option, count / 1000, share / 3 - 0.6, share / 3 + 0.6)
			end
		end
		between(topic, n / 1000, share - 0.6, share + 0.6)
	end
	return string.format("largest error of an option %.2f points", worst)
end)

test("own option chances: weights, a left out choice, 0, capitals, decimals and spaces", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR,
		config = { botVotesOramondTopics = "Shortcut = 1", botVotesOramondShortcut = "minotaurs=0; Fungi = 7.5 , catacombs=2.5" } })
	BotVotes.command("cast oramond 20000")
	local total, votes = w.oramond()
	equal("votes", total, 20000)
	equal("minotaurs", votes["shortcut.minotaurs"], nil)
	between("fungi", votes["shortcut.fungi"] / 200, 74, 76)
	equal("other topics", votes["dungeon.golems"], nil)
end)

test("all choices 0 or missing: equal chances", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR, config = { botVotesOramondTopics = "", botVotesOramondBoss = "lisa=0" } })
	BotVotes.command("cast oramond 60000")
	local _, votes = w.oramond()
	local n = 0
	for option, count in pairs(votes) do n = n + 1; between(option, count, 4700, 5300) end
	equal("options", n, 12)
end)

test("bad config texts: one warning each at the start, then ignored", function()
	local w = running({ now = PERIOD_START + HOUR, config = {
		botVotesOramondChance = "often", botVotesColoursChance = "-3", botVotesLullabyChance = "250", botVotesVintageChance = "0,4%", botVotesAnniversaryChance = "nan",
		botVotesOramondTopics = "shortcut=40,dungeons=30,boss=x,,raid", botVotesColoursWizards = "blue=3,green=1" } })
	w.pass(3 * HOUR)
	equal("warnings", w.count("WARN [BOT_VOTES]"), 7)
	equal("names the key", w.count("config.lua botVotesOramondTopics: 'dungeons=30' is ignored"), 1)
	equal("a wrong chance is off", w.count("botVotesOramondChance: 'often' is not a number, this poll is off"), 1)
	equal("250 percent is 100, a comma is a point", w.count("lullaby=100% vintage=0.4%"), 1)
	equal("votes", (w.oramond()), 0)
	-- the config is corrected and loaded again: it counts from now on
	w.config.botVotesOramondChance = "100"
	w.pass(HOUR)
	equal("votes after the correction", (w.oramond()), 59) -- the first minute only sets the clock
	equal("warnings", w.count("WARN [BOT_VOTES]"), 7)
	noErrors(w)
end)

test("0 percent and the master switch: no votes, nothing is made up for later", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR, config = { botVotesOramondChance = "0" } })
	w.pass(DAY)
	equal("votes at 0", (w.oramond()), 0)
	w.config.botVotesOramondChance = "100"
	w.pass(11 * MINUTE)
	equal("votes at 100", (w.oramond()), 10)
	w.config.botVotesEnable = "false"
	w.pass(DAY)
	equal("votes while off", (w.oramond()), 10)
	w.config.botVotesEnable = "true"
	w.pass(11 * MINUTE)
	equal("votes after it", (w.oramond()), 20)
	-- switched off while the server was off
	w.stop() w.pass(DAY) w.config.botVotesEnable = "false" w.start() w.pass(HOUR) w.stop()
	w.config.botVotesEnable = "true" w.start() w.pass(MINUTE)
	equal("votes after an off time", (w.oramond()), 20)
	noErrors(w)
end)

test("server off for 3 days: exactly the missed minutes, one clock write", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR, config = { botVotesOramondChance = "100" } })
	w.pass(10 * MINUTE)
	equal("votes before", (w.oramond()), 10)
	w.stop() w.pass(3 * DAY) w.start()
	w.writes, w.writeCount = {}, 0
	w.pass(MINUTE)
	equal("votes after", (w.oramond()), 10 + 3 * 1440 + 1)
	equal("clock writes", w.writes["bot-votes.oramond"], 1)
	between("KV writes", w.writeCount, 2, 1 + 12)
	noErrors(w)
	return w.writeCount .. " KV writes for 4321 votes"
end)

for _, reversed in ipairs({ false, true }) do
	test("off across the end of a period: old minutes to the old count, new ones to the new" .. (reversed and " (other start order)" or ""), function()
		local now = PERIOD_START + PERIOD - 2 * HOUR
		local w = running({ only = "botVotesOramondChance", now = now, reversed = reversed,
			config = { botVotesOramondChance = "100", botVotesOramondTopics = "shortcut=1", botVotesOramondShortcut = "fungi=1" } })
		w.pass(30 * MINUTE)
		equal("votes before", (w.oramond()), 30)
		w.stop() w.pass(5 * HOUR) w.start()
		-- at the first start the clock was set 1 minute after `now`: 119 minutes of the old period
		equal("old count", w.count("period 141 counted: shortcut -> fungi (119 votes)"), 1)
		equal("new tally right after the count", (w.oramond()), 0)
		w.pass(MINUTE)
		equal("new tally", (w.oramond()), 3 * 60 + 32)
		equal("result", w.kv["oramond-voting.result.shortcut"], "fungi")
		noErrors(w)
	end)
end

test("the count on a running server gets the votes of its last minutes", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + PERIOD - HOUR + 17, config = { botVotesOramondChance = "100", botVotesOramondTopics = "shortcut=1", botVotesOramondShortcut = "fungi=1" } })
	w.pass(2 * HOUR)
	equal("old count", w.count("counted: shortcut -> fungi (58 votes)"), 1)
	equal("new tally", (w.oramond()), 61)
	noErrors(w)
end)

test("off for five weeks: only the last days of the counted period and the open one", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + PERIOD - DAY, config = { botVotesOramondChance = "100", botVotesOramondTopics = "shortcut=1", botVotesOramondShortcut = "fungi=1" } })
	w.stop() w.pass(35 * DAY) w.start() w.pass(MINUTE)
	equal("counts", w.count("counted: shortcut"), 1)
	equal("old count", w.count("counted: shortcut -> fungi (1439 votes)"), 1)
	between("open tally (6 days)", (w.oramond()), 6 * 1440 - 1 + 0, 6 * 1440 + 3)
	noErrors(w)
end)

test("two starts right after each other: no minute counts twice", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR, config = { botVotesOramondChance = "100" } })
	w.pass(10 * MINUTE)
	for _ = 1, 5 do w.stop() w.pass(5) w.start() w.pass(10) end
	equal("votes", (w.oramond()), 10)
	w.pass(MINUTE)
	between("votes", (w.oramond()), 11, 12)
end)

test("the computer's clock goes back a day: no votes twice", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + 3 * DAY, config = { botVotesOramondChance = "100" } })
	w.pass(10 * MINUTE)
	w.stop() w.now = w.now - DAY w.start() w.pass(11 * MINUTE)
	equal("votes", (w.oramond()), 20)
end)

test("KV writes of a day on a running server: one per minute and one per vote", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR })
	w.writes, w.writeCount = {}, 0
	w.pass(DAY)
	equal("clock writes", w.writes["bot-votes.oramond"], 1440)
	equal("all writes", w.writeCount, 1440 + (w.oramond()))
	return "votes " .. w.oramond()
end)

test("the log: at most one line per poll in 10 minutes", function()
	local w = running({ only = "botVotesOramondChance", now = PERIOD_START + HOUR, config = { botVotesOramondChance = "100" } })
	w.pass(2 * HOUR)
	between("lines", w.count("poll=oramond"), 11, 13)
	return w.last("poll=oramond")
end)

local COLOURS_START = realOs.time({ year = 2027, month = 3, day = 15, hour = 6 })
local function colours(w) local r = w.world("colours_of_magic") return (r.orange or 0) + (r.green or 0) + (r.violet or 0) end

test("event window: nothing before the start and after the end", function()
	local w = running({ only = "botVotesColoursChance", now = COLOURS_START - 2 * HOUR, config = { botVotesColoursChance = "100" }, events = { colours_of_magic = { { COLOURS_START, COLOURS_START + 8 * DAY } } } })
	w.pass(110 * MINUTE)
	equal("votes before", colours(w), 0)
	equal("writes before", w.writes["bot-votes.colours"], 1)
	w.pass(HOUR)
	between("votes 51 minutes after the start", colours(w), 50, 51)
	w.pass(8 * DAY)
	equal("votes after the end", colours(w), 8 * 1440)
	w.pass(5 * DAY)
	equal("votes 5 days later", colours(w), 8 * 1440)
	-- the restart settles the event: the votes stay, a winner is there
	w.stop() w.start() w.pass(HOUR)
	equal("votes after the restart", colours(w), 8 * 1440)
	equal("settled", w.world("colours_of_magic").winner ~= "", true)
	noErrors(w)
end)

test("Colours of Magic by default: about 115 votes, all three wizards win some of 60 events", function()
	local sum, wins = 0, { orange = 0, green = 0, violet = 0, [""] = 0 }
	for _ = 1, 60 do
		local w = running({ only = "botVotesColoursChance", now = COLOURS_START - HOUR, events = { colours_of_magic = { { COLOURS_START, COLOURS_START + 8 * DAY } } } })
		w.stop() w.pass(9 * DAY) w.start()
		sum = sum + colours(w)
		local winner = w.world("colours_of_magic").winner
		wins[winner] = wins[winner] + 1
		noErrors(w)
	end
	between("mean votes", sum / 60, 110, 121)
	for _, name in ipairs({ "orange", "green", "violet" }) do between("wins of " .. name, wins[name], 8, 32) end
	return string.format("mean %.1f, wins orange %d green %d violet %d nobody %d", sum / 60, wins.orange, wins.green, wins.violet, wins[""])
end)

test("off from before the start until after the end of an event: its votes are there when it is settled", function()
	local w = running({ only = "botVotesColoursChance", now = COLOURS_START - DAY, config = { botVotesColoursChance = "100", botVotesColoursWizards = "green=1" }, events = { colours_of_magic = { { COLOURS_START, COLOURS_START + 8 * DAY } } } })
	w.stop() w.pass(12 * DAY) w.start()
	equal("ended", w.count("ended: orange=0 green=11520 violet=0 -> green"), 1)
	w.pass(HOUR)
	equal("votes later", colours(w), 11520)
	noErrors(w)
end)

local BEWITCHED = realOs.time({ year = 2027, month = 6, day = 21, hour = 6 })
local function bewitched(config, now) return running({ only = "botVotesBewitchedChance", now = now or BEWITCHED + MINUTE, config = config, events = { bewitched = { { BEWITCHED, BEWITCHED + 4 * DAY } } } }) end

test("Bewitched by default: a phase is full after about 6.7 of 8 hours, all 12 phases, the world wins", function()
	local w = bewitched()
	local full, at = {}, nil
	for minute = 1, 4 * 1440 + 10 do
		w.pass(MINUTE)
		local r = w.world("bewitched")
		if r.got == 200 and not full[r.phase] then full[r.phase] = (w.now - BEWITCHED) / HOUR - (r.phase - 1) * 8 end
	end
	local sum = 0
	equal("full phases", #full, 12)
	for _, hours in ipairs(full) do sum = sum + hours; between("hours of a phase", hours, 5, 8) end
	between("mean hours", sum / 12, 6.2, 7.2)
	w.stop() w.start()
	equal("won", w.world("bewitched").result, 1)
	noErrors(w)
	return string.format("mean %.1f h", sum / 12)
end)

test("Bewitched: off across a phase end, the missed ingredients of the old phase count first", function()
	local w = bewitched({ botVotesBewitchedChance = "50" })
	w.pass(5 * HOUR)
	between("ingredients", w.world("bewitched").got, 110, 190)
	w.stop() w.pass(4 * HOUR) w.start() w.pass(2 * MINUTE)
	equal("result", w.world("bewitched").result, 0)
	equal("phase", w.world("bewitched").phase, 2)
	between("ingredients of phase 2", w.world("bewitched").got, 15, 50)
	noErrors(w)
end)

test("Bewitched: too few ingredients fail the event as for players, then nothing is added", function()
	local w = bewitched({ botVotesBewitchedChance = "10" })
	w.pass(9 * HOUR)
	equal("result", w.world("bewitched").result, 2)
	local got = w.world("bewitched").got
	w.pass(5 * HOUR)
	equal("ingredients", w.world("bewitched").got, got)
	equal("the curse is announced", w.broadcasts[#w.broadcasts]:find("curse", 1, true) ~= nil, true)
	noErrors(w)
end)

test("Bewitched: never more than 200 in a phase", function()
	local w = bewitched({ botVotesBewitchedChance = "100" })
	w.pass(5 * HOUR)
	equal("ingredients", w.world("bewitched").got, 200)
	equal("complete once", w.count("phase 1 complete"), 1)
end)

local LULLABY = realOs.time({ year = 2027, month = 5, day = 7, hour = 6 })
local VINTAGE = realOs.time({ year = 2027, month = 10, day = 1, hour = 6 })
test("Demon's Lullaby and Autumn Vintage by default: near the goal at the end, 40 events each", function()
	local infants, loads, wonL, wonV = 0, 0, 0, 0
	for _ = 1, 40 do
		local w = running({ now = LULLABY - HOUR, events = { demons_lullaby = { { LULLABY, LULLABY + 7 * DAY } }, autumn_vintage = { { VINTAGE, VINTAGE + 7 * DAY } } } })
		w.stop() w.pass(7 * DAY + 2 * HOUR) w.start()
		infants = infants + w.world("demons_lullaby").returned
		wonL = wonL + (w.world("demons_lullaby").result == 1 and 1 or 0)
		w.stop() w.now = VINTAGE + HOUR w.start() w.pass(MINUTE) w.stop() w.now = VINTAGE + 7 * DAY + HOUR w.start()
		loads = loads + w.world("autumn_vintage").loads
		wonV = wonV + (w.world("autumn_vintage").result == 1 and 1 or 0)
		noErrors(w)
	end
	between("mean infants", infants / 40, 493, 515)
	between("mean loads", loads / 40, 37, 44)
	between("won lullaby", wonL, 10, 34)
	between("won vintage", wonV, 10, 34)
	return string.format("infants %.1f of 500 (won %d of 40), loads %.1f of 40 (won %d of 40)", infants / 40, wonL, loads / 40, wonV)
end)

local BIRTHDAY = realOs.time({ year = 2027, month = 1, day = 7, hour = 6 })
test("Anniversary by default: parties about every 6 hours, no rags during a party", function()
	local parties = 0
	for _ = 1, 10 do
		local w = running({ only = "botVotesAnniversaryChance", now = BIRTHDAY + MINUTE, events = { anniversary = { { BIRTHDAY, BIRTHDAY + 3 * DAY } } } })
		for _ = 1, 3 * 1440 - 10 do
			w.pass(MINUTE)
			local r = w.world("anniversary")
			if (r.partyUntil or 0) > w.now then equal("rags during the party", r.rags, 0) end
			between("rags", r.rags, 0, 29)
		end
		parties = parties + w.world("anniversary").parties
		equal("announced", #w.broadcasts, 1 + w.world("anniversary").parties)
		noErrors(w)
	end
	between("parties per event", parties / 10, 10.5, 13)
	return string.format("%.1f parties in 3 days", parties / 10)
end)

test("Anniversary: a long time off starts one party, not several", function()
	local w = running({ only = "botVotesAnniversaryChance", now = BIRTHDAY + MINUTE, config = { botVotesAnniversaryChance = "100" }, events = { anniversary = { { BIRTHDAY, BIRTHDAY + 3 * DAY } } } })
	w.stop() w.pass(DAY) w.start() w.pass(2 * MINUTE)
	equal("parties", w.world("anniversary").parties, 1)
	equal("rags", w.world("anniversary").rags, 0)
	noErrors(w)
end)

test("GM command: status, roll, cast, add, wrong words", function()
	local w = running({ now = PERIOD_START + HOUR })
	equal("lines of the status", #BotVotes.command(""), 7)
	equal("closed", BotVotes.command("roll colours 100")[1], "colours is closed")
	equal("add", BotVotes.command("add oramond boss.lisa 5")[1]:match("^add oramond 5: hits=5 options=boss.lisa:5 "), "add oramond 5: hits=5 options=boss.lisa:5 ")
	equal("tally", select(2, w.oramond())["boss.lisa"], 5)
	equal("unknown option", BotVotes.command("add oramond lisa 5")[1]:find("options of oramond: shortcut.minotaurs", 1, true), 1)
	for _, text in ipairs({ "x", "roll", "roll nobody 5", "roll oramond", "roll oramond -1", "roll oramond x", "add oramond boss.lisa", "cast oramond 1e9", "cast oramond nan" }) do
		equal(text, BotVotes.command(text)[1]:find("usage:", 1, true), 1)
	end
	local before = w.oramond()
	BotVotes.command("roll oramond 100000")
	between("votes of 100000 minutes", w.oramond() - before, 1350, 1650)
	noErrors(w)
end)

test("a player's votes and actions go through the same functions", function()
	local w = running({ now = PERIOD_START + HOUR })
	local storage = { [1] = 30, [2] = 0, [3] = 0 }
	local player = { getStorageValue = function(_, k) return storage[k] end, setStorageValue = function(_, k, v) storage[k] = v end }
	equal("cast", OramondVoting.castVotes(player, "shortcut", "fungi", 20), true)
	equal("tally", select(2, w.oramond())["shortcut.fungi"], 20)
	equal("rights left", storage[1], 10)
	equal("no right left", OramondVoting.castVotes(player, "shortcut", "fungi", 20), false)
	equal("rank too low", OramondVoting.castVotes(player, "boss", "lisa", 5), false)
	equal("unknown option", OramondVoting.addVotes("boss", "nobody", 5), false)
	equal("votes cast", storage[2], 20)
end)

test("a server without these events", function()
	local w = World({ now = PERIOD_START + HOUR })
	local all = SCRIPTS
	SCRIPTS = { "data/scripts/bot_events/vote_sim.lua" }
	w.start() SCRIPTS = all
	w.pass(HOUR)
	equal("status", #BotVotes.command("status"), 7)
	equal("votes", (w.oramond()), 0)
	noErrors(w)
end)

print(string.format("%d passed, %d failed", passed, failed))
realOs.exit(failed == 0 and 0 or 1)
