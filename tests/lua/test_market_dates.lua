-- Tests for "NEW DATES AT THE START" in data/scripts/globalevents/bot_market.lua: a server that was off
-- for days or months, or a new one with the offers of the database seed.
-- Run from the repository root with: luajit tests/lua/test_market_dates.lua  (or lua5.4)
-- Runs the real code against a fake database: no C++ build, running server or database is needed.
local load = loadstring or load
local file = assert(io.open(arg and arg[1] or "data/scripts/globalevents/bot_market.lua", "rb"))
local script = file:read("*a"):gsub("\r\n", "\n")
file:close()
local from = assert(script:find("-- NEW DATES AT THE START", 1, true), "no date change in the script")
local to = assert(script:find("-- DEPTH REFRESH", from, true))
local chunk = "local PASSES_ENABLED, PURGE_MAX_AGE_SECS = ...\n" .. script:sub(from, to - 1)
local DAY, NOW = 86400, 1800000000
local failed, passed = 0, 0

-- options: old (offers past the age limit), countFails, updateFails, duration, disabled, passesOff, reload
local function start(options)
	local seen = { updates = {}, counts = {}, info = {}, warn = {} }
	local env = {
		string = string, math = math,
		os = { time = function() return NOW end },
		Game = { monotonicMs = function() return 0 end },
		configKeys = { MARKET_OFFER_DURATION = 1 },
		configManager = { getNumber = function() return options.duration or 30 * DAY end },
		BOT_CONFIG = { MASTER_DISABLE = options.disabled or false },
		Result = { getNumber = function() return options.old or 0 end, free = function() end },
		BotLog = {
			info = function(text) seen.info[#seen.info + 1] = text end,
			warn = function(text) seen.warn[#seen.warn + 1] = text end,
		},
		db = {
			storeQuery = function(query) seen.counts[#seen.counts + 1] = query return not options.countFails and 1 or false end,
			query = function(query) seen.updates[#seen.updates + 1] = query return not options.updateFails end,
		},
	}
	local fn = assert(load(chunk))
	if setfenv then setfenv(fn, env) else fn = assert(_G.load(chunk, "dates", "t", env)) end
	fn(not options.passesOff, 7 * DAY)
	if options.reload then fn(true, 7 * DAY) end
	return seen
end

local function test(name, body)
	local ok, message = pcall(body)
	if ok then passed = passed + 1 else failed = failed + 1 end
	print((ok and "ok    " or "FAIL  ") .. name .. (ok and "" or ": " .. tostring(message)))
end

-- Age limit and longest new age, in seconds, as the UPDATE has them.
local function ages(query)
	local newest, spread = query:match("SET `created` = (%d+) %- FLOOR%(RAND%(%) %* (%d+)%)")
	local limit, future = query:match("`created` < (%d+) OR `created` > (%d+)")
	assert(tonumber(newest) == NOW and tonumber(future) == NOW, query)
	return NOW - limit, tonumber(spread)
end

test("old bot offers get dates below the purge age, in one statement", function()
	local seen = start({ old = 20516 })
	assert(#seen.updates == 1)
	local limit, spread = ages(seen.updates[1])
	assert(limit == 7 * DAY and spread == 6 * DAY, limit .. " " .. spread)
	assert(seen.info[1]:find("renewed=20516", 1, true))
end)
test("only offers of the bot account", function()
	local query = start({ old = 5 }).updates[1]
	assert(query:find("`account_id` = 65000", 1, true), query)
	assert(query:find("AND (`created` <", 1, true), "the OR needs its brackets")
end)
test("nothing old: nothing changes, and the log says so", function()
	local seen = start({ old = 0 })
	assert(#seen.updates == 0 and seen.info[1]:find("renewed=0", 1, true) and #seen.warn == 0)
end)
test("a script reload does not do it again", function()
	assert(#start({ old = 5, reload = true }).updates == 1)
end)
test("not with the bots or their market switched off", function()
	assert(#start({ old = 5, disabled = true }).counts == 0)
	assert(#start({ old = 5, passesOff = true }).counts == 0)
end)
test("a shorter marketOfferDuration counts", function()
	local limit, spread = ages(start({ old = 5, duration = 3 * DAY }).updates[1])
	assert(limit == 3 * DAY and spread < 3 * DAY, limit .. " " .. spread)
end)
test("a failed count or update is a warning", function()
	local count, update = start({ countFails = true }), start({ old = 5, updateFails = true })
	assert(#count.warn == 1 and #count.updates == 0 and #count.info == 0)
	assert(#update.warn == 1 and #update.info == 0)
end)

print(string.format("%d passed, %d failed", passed, failed))
if failed > 0 then os.exit(1) end
