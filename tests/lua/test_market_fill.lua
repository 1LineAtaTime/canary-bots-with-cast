-- Tests for the market fill (the end of data/scripts/globalevents/bot_market.lua).
-- Run from the repository root with: luajit tests/lua/test_market_fill.lua  (or lua5.4)
-- Runs the real code against a simulated clock and a simulated bot DB worker (one connection, first in
-- first out, a cost per statement): no C++ build, running server or database is needed.
local scriptPath = arg and arg[1] or "data/scripts/globalevents/bot_market.lua"
local settingsPath = "data/scripts/lib/bot_market_data.lua"
local load = loadstring or load
local realOs = os
local failed, passed = 0, 0

local function read(path)
	local file = assert(io.open(path, "rb"))
	local text = file:read("*a"):gsub("\r\n", "\n")
	file:close()
	return text
end

local script = read(scriptPath)
local from = assert(script:find("-- MARKET FILL:", 1, true), "no market fill in " .. scriptPath)
-- What the fill uses from the rest of its file.
local chunk = "local marketNowMs, ensureLoaded = ...\nlocal PASSES_ENABLED, PURGE_MAX_AGE_SECS = true, 7 * 24 * 3600\n" .. script:sub(from)
local settings = {}
for key, value in read(settingsPath):gmatch("\nBotMarket%.(FILL_[%w_]+) = (%d+)") do
	settings[key] = tonumber(value)
end

-- options: ms (cost of a statement; number or function(seconds)), bots, cap, perBot (offers each bot already has),
-- fails(query, seconds) = true, silent(query, seconds) = true, pickNothing, seconds, reloadAt
local function run(options)
	local world = { now = 0, queue = {}, logs = {}, rows = {}, total = 0, thinks = {}, waitMax = 0, refreshes = 0, refused = 0, inserts = 0, runs = 0, held = {} }
	local bots, cap = options.bots or 200, options.cap or 100
	local guids = {}
	for i = 1, bots do
		guids[i] = 70000 + i
		world.rows[guids[i]] = type(options.perBot) == "function" and options.perBot(i) or options.perBot or 0
		world.total = world.total + world.rows[guids[i]]
	end
	os = setmetatable({ time = function() return 1000000 + math.floor(world.now / 1000) end }, { __index = realOs })
	local function put(job)
		job.queuedAt = world.now
		world.queue[#world.queue + 1] = job
	end
	MARKETACTION_BUY, MARKETACTION_SELL, BOT_CONFIG = 0, 1, nil
	BotLog = {
		debug = function(text) world.logs[#world.logs + 1] = text end,
		info = function(text) world.logs[#world.logs + 1] = text end,
		warn = function(text) world.logs[#world.logs + 1] = "WARN " .. text end,
	}
	local results = {}
	Result = {
		getNumber = function(id, column) return results[id][results[id].at][column] end,
		next = function(id) results[id].at = results[id].at + 1; return results[id][results[id].at] ~= nil end,
		free = function(id) assert(results[id], "freed twice"); results[id] = nil end,
	}
	db = { botAsyncStoreQuery = function(query, callback)
		put({ query = query, done = function(broken)
			if broken then return callback(false) end
			local rows = { at = 1 }
			if query:find("market_offers", 1, true) then
				for _, guid in ipairs(guids) do
					if world.rows[guid] > 0 then rows[#rows + 1] = { pid = guid, n = world.rows[guid], live = world.rows[guid] } end
				end
				if query:find("UNION ALL SELECT 0, 0, 0", 1, true) then rows[#rows + 1] = { pid = 0, n = 0, live = 0 } end
			else
				rows[1] = { ok = 1 }
			end
			if #rows == 0 then return callback(false) end
			results[#world.logs + world.now * 1000] = rows
			callback(#world.logs + world.now * 1000)
		end })
	end }
	Game = { botCreateMarketOffer = function(guid)
		put({ query = "INSERT", done = function(broken)
			if broken then return end
			world.inserts = world.inserts + 1
			if world.rows[guid] >= cap then world.refused = world.refused + 1 return end
			world.rows[guid] = world.rows[guid] + 1
			world.total = world.total + 1
		end })
		return true
	end }
	BotMarket = {
		botGuids = guids, BOT_ACCOUNT_ID = 65000, MAX_OFFERS_PER_BOT = cap, prices = {}, depthLoadedAt = 0,
		_loadBots = function() end, _rebuildUncovered = function() world.rebuilt = true end,
		refreshDepth = function() world.refreshes = world.refreshes + 1 end,
		pickOffer = function() if not options.pickNothing then return 3031, world.now % 2 end end,
		computeListingPrice = function() return 100 end, rollTier = function() return 0 end,
		rollStackSize = function() return 1 end, rollAnonymous = function() return false end,
		noteOfferCreated = function() end, noteOfferFailed = function() end,
	}
	for key, value in pairs(settings) do BotMarket[key] = value end
	GlobalEvent = function()
		return { interval = function() end, register = function(event) world.thinks = { event } end }
	end
	local function loadScript()
		assert(load(chunk, "@market_fill"))(function() return world.now end, function() return true end)
	end
	loadScript()

	local busyUntil, current = 0, nil
	for now = 0, (options.seconds or 1500) * 1000, 10 do
		world.now = now
		local seconds = now / 1000
		if options.reloadAt and seconds == options.reloadAt then loadScript() end
		-- the worker: several cheap statements fit in one step
		while true do
			if current and busyUntil <= now then
				local job = current
				current = nil
				if job.probe then
					world.waitMax = math.max(world.waitMax, now - job.queuedAt)
				elseif options.silent and options.silent(job.query, seconds) then
					world.held[#world.held + 1] = job
				else
					job.done(options.fails and options.fails(job.query, seconds))
				end
			end
			if current or #world.queue == 0 then break end
			current = table.remove(world.queue, 1)
			busyUntil = math.max(busyUntil, now - 10) + (type(options.ms) == "function" and options.ms(seconds) or options.ms or 3)
		end
		if now % 1000 == 500 then put({ probe = true, query = "probe" }) end -- a position save, a command, ...
		if now % 250 == 0 then world.thinks[1].onThink(250) end
		if options.each then options.each(world, seconds) end
	end
	os = realOs
	world.text = table.concat(world.logs, "\n")
	world.starts = select(2, world.text:gsub("%[MARKET_FILL%] start", ""))
	world.reason = world.text:match("done reason=([%w_]+)")
	world.secs = tonumber(world.text:match("secs=(%d+)"))
	world.batchWait = tonumber(world.text:match("waitMsMax=(%d+) *$") or world.text:match("waitMsMax=(%d+)"))
	world.most = 0
	for _, n in pairs(world.rows) do world.most = math.max(world.most, n) end
	return world
end

local function test(name, body)
	local ok, err = pcall(body)
	os = realOs
	if ok then passed = passed + 1 else failed = failed + 1 end
	print((ok and "ok    " or "FAIL  ") .. name .. (ok and "" or ": " .. tostring(err)))
end

local function equal(what, value, wanted)
	if value ~= wanted then error(string.format("%s is %s, not %s", what, tostring(value), tostring(wanted)), 2) end
end

local function below(what, value, limit)
	if not value or value >= limit then error(string.format("%s is %s, not below %s", what, tostring(value), tostring(limit)), 2) end
end

local function full(name, options, waitLimit, secsLimit)
	test(name, function()
		local w = run(options)
		equal("reason", w.reason, "target")
		equal("offers", w.total, 18000)
		equal("refused", w.refused, 0)
		equal("fills", w.starts, 1)
		below("wait of another job (ms)", w.waitMax, waitLimit)
		below("time of the fill (s)", w.secs, secsLimit)
	end)
end

full("fast database: as fast as before", { ms = 3 }, 500, 180)
full("25 ms per statement", { ms = 25, seconds = 1500 }, 1000, 1200)
full("100 ms per statement", { ms = 100, seconds = 4000 }, 1300, 3600)

test("400 ms per statement: slow, but nobody waits long", function()
	local w = run({ ms = 400, seconds = 900 })
	below("wait of another job after the first batch (ms)", w.waitMax, 4600)
	equal("still filling", w.reason, nil)
end)

test("the database gets 30 times slower in the middle", function()
	local w = run({ ms = function(s) return s < 120 and 3 or 90 end, seconds = 600 })
	below("wait of another job (ms)", w.waitMax, 5000)
end)

test("a fill is off on a full market", function()
	local w = run({ perBot = 90, seconds = 300 })
	equal("fills", w.starts, 0)
	equal("inserts", w.inserts, 0)
end)

test("top-up of a half full market ends at the target", function()
	local w = run({ perBot = 50, seconds = 300 })
	equal("reason", w.reason, "target")
	equal("offers", w.total, 18000)
end)

test("bots over and at their limit get nothing more", function()
	local w = run({ perBot = function(i) return i <= 20 and 100 or 0 end, seconds = 400 })
	equal("reason", w.reason, "target")
	equal("refused", w.refused, 0)
	equal("most offers of a bot", w.most, 100)
end)

test("nothing to list: saturated, without a query per try", function()
	local w = run({ pickNothing = true, seconds = 120 })
	equal("reason", w.reason, "saturated")
	equal("inserts", w.inserts, 0)
end)

test("a failed count fills nothing and counts again", function()
	local w = run({ perBot = 90, seconds = 400, fails = function(_, s) return s < 100 end })
	equal("fills", w.starts, 0)
	equal("failed count in the log", w.text:find("count failed", 1, true) ~= nil, true)
	equal("counted again", w.text:find("-> skip", 1, true) ~= nil, true)
end)

test("a count answered after its retry does not disturb the running fill", function()
	local w = run({ ms = 25, seconds = 1500,
		silent = function(query, s) return query:find("UNION ALL", 1, true) and s < 100 end,
		each = function(world, s)
			if s == 600 and #world.held > 0 then table.remove(world.held).done() end
		end })
	equal("late answers left", #w.held, 0)
	equal("fills", w.starts, 1)
	equal("reason", w.reason, "target")
	equal("offers", w.total, 18000)
	below("wait of another job (ms)", w.waitMax, 1000)
end)

test("a failed marker ends the fill, the next check finishes it", function()
	local w = run({ seconds = 600, fails = function(_, s) return s > 110 and s < 115 end })
	equal("reason", w.reason, "db_error")
	equal("fills", w.starts, 2)
	equal("offers", w.total, 18000)
	equal("ledger read again", w.refreshes, 2)
end)

test("a lost answer ends the fill after two minutes, a late one changes nothing", function()
	local late = false
	local w = run({ seconds = 900,
		silent = function(query, s) return query:find("SELECT 1", 1, true) and s > 110 and s < 112 end,
		each = function(world, s)
			if s == 400 and #world.held > 0 then
				late = #world.held
				for _, job in ipairs(world.held) do job.done() end
			end
		end })
	equal("late answers", late, 1)
	equal("reason", w.reason, "no_answer")
	equal("fills", w.starts, 2)
	equal("offers", w.total, 18000)
end)

test("a script reload in the middle leaves one fill", function()
	local w = run({ ms = 25, seconds = 1500, reloadAt = 130 })
	equal("fills", w.starts, 2)
	equal("finished", select(2, w.text:gsub("done reason=", "")), 1)
	equal("offers", w.total, 18000)
	below("wait of another job (ms)", w.waitMax, 1000)
end)

print(string.format("%d passed, %d failed", passed, failed))
realOs.exit(failed == 0 and 0 or 1)
