-- Fork only: simulated bot votes. Bots take part in the world's votes and shared counters without being awake: every
-- minute of real time each open poll below rolls its chance from config.lua, and a hit adds one vote to the same tally a
-- player's vote goes to. No bot is woken, moved or changed.
--
-- Time: the unix time up to which a poll was rolled is kept in the world KV `bot-votes`/<poll>, so the minutes the server
-- was off are rolled at the next start. Only minutes between the start and the end of the running count are rolled. A
-- count whose time is over gets its last votes right before it is counted (OramondVoting.onBeforeCount,
-- AnnualEvents.onBeforeCount). A poll that is switched off forgets its time: nothing is made up for later.
--
-- Settings: botVotes* in config.lua. GM: /botvotes (data/scripts/talkactions/god/bot_votes.lua), or the bot_commands
-- queue: _global | votes status. Log: "[BOT_VOTES] poll= minutes= hits= options= tally= next=", at most every 10 minutes.

BotVotes = BotVotes or {}

local MINUTE = 60
local LOG_SECS = 10 * 60
local GM_MAX = 100000 -- the most minutes or votes of one GM command

local function log(text)
	BotLog.debug("[BOT_VOTES] {}", text)
end

-- -----------------------------------------------------------------------------------------
-- The polls
--   chance    config key: chance per minute in percent
--   choices   { { list of options, config key of their shares, prefix of the option ids }, ... }
--   groups    config key of the shares of those lists, when there is more than one
--   window()  start and end (unix time) of the running count, nil when there is none
--   add(option, n)  adds n votes to the real tally, returns how many it took
--   tally()   the real tally as text
-- -----------------------------------------------------------------------------------------
local function eventWindow(id)
	return function()
		local window = AnnualEvents and AnnualEvents.window(id)
		if window then
			return window.startTs, window.endTs
		end
	end
end

local function worldRecord(id)
	local world = kv.scoped(id):get("world")
	return type(world) == "table" and world or {}
end

local ORAMOND = {
	{ "shortcut", { "minotaurs", "fungi", "catacombs" }, "BOT_VOTES_ORAMOND_SHORTCUT" },
	{ "dungeon", { "golems", "minotaurs", "wrath" }, "BOT_VOTES_ORAMOND_DUNGEON" },
	{ "boss", { "bullwark", "lisa", "gloothfairy" }, "BOT_VOTES_ORAMOND_BOSS" },
	{ "raid", { "minotaurs", "mechanical", "wildlife" }, "BOT_VOTES_ORAMOND_RAID" },
}
local WIZARDS = { "orange", "green", "violet" }

local polls = {
	{
		id = "oramond",
		chance = "BOT_VOTES_ORAMOND_CHANCE",
		groups = "BOT_VOTES_ORAMOND_TOPICS",
		choices = ORAMOND,
		window = function()
			local period = OramondVoting and kv.scoped("oramond-voting"):get("period")
			if period then
				return OramondVoting.nextCount(period - 1), OramondVoting.nextCount(period)
			end
		end,
		add = function(option, n)
			local topic, name = option:match("^(.-)%.(.+)$")
			return OramondVoting.addVotes(topic, name, n) and n or 0
		end,
		tally = function()
			local topics = {}
			for _, topic in ipairs(ORAMOND) do
				local votes = {}
				for _, name in ipairs(topic[2]) do
					votes[#votes + 1] = string.format("%s:%d", name, OramondVoting.getVotes(topic[1], name))
				end
				topics[#topics + 1] = topic[1] .. "(" .. table.concat(votes, ",") .. ")"
			end
			return table.concat(topics, ",")
		end,
	},
	{
		id = "colours",
		chance = "BOT_VOTES_COLOURS_CHANCE",
		choices = { { "", WIZARDS, "BOT_VOTES_COLOURS_WIZARDS" } },
		window = eventWindow("colours_of_magic"),
		add = function(option, n)
			return ColoursOfMagic.addVotes(option, n) and n or 0
		end,
		tally = function()
			local world, votes = worldRecord("colours_of_magic"), {}
			for _, name in ipairs(WIZARDS) do
				votes[#votes + 1] = string.format("%s:%d", name, tonumber(world[name]) or 0)
			end
			return table.concat(votes, ",")
		end,
	},
	{
		id = "bewitched",
		chance = "BOT_VOTES_BEWITCHED_CHANCE",
		choices = { { "", { "ingredient" } } },
		window = function()
			if Bewitched then
				return Bewitched.phaseWindow()
			end
		end,
		add = function(_, n)
			return Bewitched.addIngredients(n)
		end,
		tally = function()
			local world = worldRecord("bewitched")
			return string.format("phase:%d,ingredients:%d", tonumber(world.phase) or 1, tonumber(world.got) or 0)
		end,
	},
	{
		id = "lullaby",
		chance = "BOT_VOTES_LULLABY_CHANCE",
		choices = { { "", { "infant" } } },
		window = eventWindow("demons_lullaby"),
		add = function(_, n)
			DemonsLullaby.addReturned(n)
			return n
		end,
		tally = function()
			return string.format("infants:%d", tonumber(worldRecord("demons_lullaby").returned) or 0)
		end,
	},
	{
		id = "vintage",
		chance = "BOT_VOTES_VINTAGE_CHANCE",
		choices = { { "", { "load" } } },
		window = eventWindow("autumn_vintage"),
		add = function(_, n)
			AutumnVintage.addLoads(n)
			return n
		end,
		tally = function()
			return string.format("loads:%d", tonumber(worldRecord("autumn_vintage").loads) or 0)
		end,
	},
	{
		id = "anniversary",
		chance = "BOT_VOTES_ANNIVERSARY_CHANCE",
		choices = { { "", { "rag" } } },
		window = eventWindow("anniversary"),
		add = function(_, n)
			return Anniversary.addRags(n, "rags")
		end,
		tally = function()
			local world = Anniversary.world()
			return string.format("rags:%d,parties:%d", tonumber(world.rags) or 0, tonumber(world.parties) or 0)
		end,
	},
}
local pollById = {}
for _, poll in ipairs(polls) do
	pollById[poll.id] = poll
end

-- -----------------------------------------------------------------------------------------
-- config.lua: read anew when a text changes (a config reload), so a mistake is reported once
-- -----------------------------------------------------------------------------------------
-- "1.5", "1,5" or "1.5%" -> 1.5; nil for anything that is no number from 0 up
local function numberOf(text)
	local n = tonumber((text:gsub("%%", ""):gsub(",", ".")))
	return n and n >= 0 and n < math.huge and n or nil
end

local parsed = {}
local function setting(key, parse)
	local text = configKeys[key] and configManager.getString(configKeys[key]) or ""
	local known = parsed[key]
	if not known or known.text ~= text then
		known = { text = text, value = parse(text) }
		parsed[key] = known
	end
	return known.value
end

-- key: BOT_VOTES_ORAMOND_CHANCE is botVotesOramondChance in config.lua
local function warn(key, text, why)
	BotLog.warn("[BOT_VOTES] config.lua {}: '{}' {}", key:lower():gsub("_(%l)", string.upper), text, why)
end

local function chanceOf(poll)
	return setting(poll.chance, function(text)
		local n = numberOf(text)
		if not n and text:find("%S") then
			warn(poll.chance, text, "is not a number, this poll is off")
		end
		return math.min(n or 0, 100)
	end)
end

-- "a=2,b=1" -> { a = 0.67, b = 0.33 } for the names a, b; no share above 0 at all: equal shares
local function sharesOf(key, names)
	local function parse(text)
		local shares, total = {}, 0
		for _, name in ipairs(names) do
			shares[name] = 0
		end
		for part in text:gmatch("[^,;]+") do
			local name, value = part:lower():match("^%s*([%w_]+)%s*=%s*(.-)%s*$")
			local n = value and numberOf(value)
			if shares[name or ""] and n then
				total = total - shares[name] + n
				shares[name] = n
			elseif part:find("%S") then
				warn(key, part, "is ignored, known are: " .. table.concat(names, ", ") .. " (name=number)")
			end
		end
		for _, name in ipairs(names) do
			shares[name] = total > 0 and shares[name] / total or 1 / #names
		end
		return shares
	end
	return key and setting(key, parse) or parse("")
end

-- every option of a poll with its chance, all chances together are 1
local function optionsOf(poll)
	local groups = {}
	for _, choice in ipairs(poll.choices) do
		groups[#groups + 1] = choice[1]
	end
	local options, groupShares = {}, sharesOf(poll.groups, groups)
	for _, choice in ipairs(poll.choices) do
		local shares = sharesOf(choice[3], choice[2])
		for _, name in ipairs(choice[2]) do
			options[#options + 1] = { id = choice[1] == "" and name or choice[1] .. "." .. name, chance = groupShares[choice[1]] * shares[name] }
		end
	end
	return options
end

local function enabled()
	return configKeys.BOT_VOTES_ENABLE ~= nil and configManager.getBoolean(configKeys.BOT_VOTES_ENABLE)
end

-- -----------------------------------------------------------------------------------------
-- Rolling
-- -----------------------------------------------------------------------------------------
-- How many of n minutes hit when each has the chance p. Jumps from hit to hit, so weeks cost no more than their hits.
local function hitsIn(n, p)
	if p >= 1 then
		return n
	elseif p < 1e-9 then
		return 0
	end
	local hits, at, miss = 0, 0, math.log(1 - p)
	while true do
		at = at + 1 + math.floor(math.log(1 - math.random()) / miss)
		if at > n then
			return hits
		end
		hits = hits + 1
	end
end

local function pick(options)
	local r = math.random()
	local last
	for _, option in ipairs(options) do
		if option.chance > 0 then
			last = option.id
			r = r - option.chance
			if r < 0 then
				break
			end
		end
	end
	return last
end

local function optionText(poll, votes)
	local list = {}
	for _, option in ipairs(optionsOf(poll)) do
		if votes[option.id] then
			list[#list + 1] = option.id .. ":" .. votes[option.id]
		end
	end
	return #list > 0 and table.concat(list, ",") or "-"
end

-- n votes now, options by their chances: { [option] = votes the tally took }
local function vote(poll, n)
	local options, wanted, votes = optionsOf(poll), {}, {}
	for _ = 1, n do
		local id = pick(options)
		wanted[id] = (wanted[id] or 0) + 1
	end
	for _, option in ipairs(options) do
		local taken = wanted[option.id] and poll.add(option.id, wanted[option.id]) or 0
		if taken > 0 then
			votes[option.id] = taken
		end
	end
	return votes
end

local since = {} -- per poll: what happened since its last log line

local function report(poll, now, minutes, hits, votes, countAt)
	local sum = since[poll.id] or { minutes = 0, hits = 0, votes = {} }
	since[poll.id] = sum
	sum.minutes, sum.hits = sum.minutes + minutes, sum.hits + hits
	for id, n in pairs(votes) do
		sum.votes[id] = (sum.votes[id] or 0) + n
	end
	-- the first roll after a start is always logged, later ones when there was a vote
	if sum.loggedAt and (sum.hits == 0 or now - sum.loggedAt < LOG_SECS) then
		return
	end
	log(string.format("poll=%s minutes=%d hits=%d options=%s tally=%s next=%s", poll.id, sum.minutes, sum.hits, optionText(poll, sum.votes), poll.tally(), os.date("%Y-%m-%d %H:%M", countAt)))
	since[poll.id] = { minutes = 0, hits = 0, votes = {}, loggedAt = now }
end

local function roll(poll)
	local store = kv.scoped("bot-votes")
	local done = store:get(poll.id)
	local chance = enabled() and chanceOf(poll) or 0
	if chance <= 0 then
		if done then
			store:remove(poll.id)
		end
		return
	end
	local now = os.time()
	if not done or done > now then -- the first roll ever, or the computer's clock was set back
		store:set(poll.id, now)
		return
	end
	local from, to = poll.window()
	if not from then
		return
	end
	from = math.max(from, done)
	local minutes = math.floor((math.min(now, to) - from) / MINUTE)
	if minutes < 1 then
		return
	end
	store:set(poll.id, from + minutes * MINUTE)
	local hits = hitsIn(minutes, chance / 100)
	report(poll, now, minutes, hits, vote(poll, hits), to)
end

-- one broken poll must not stop the others
local function rollSafely(poll)
	local ok, err = pcall(roll, poll)
	if not ok then
		BotLog.error("[BOT_VOTES] {}: {}", poll.id, tostring(err))
	end
end

-- the last votes of a count whose time is over
if OramondVoting then
	OramondVoting.onBeforeCount = function()
		rollSafely(pollById.oramond)
	end
end
if AnnualEvents then
	local pollOfEvent = { colours_of_magic = "colours", bewitched = "bewitched", demons_lullaby = "lullaby", autumn_vintage = "vintage", anniversary = "anniversary" }
	AnnualEvents.onBeforeCount = function(eventId)
		if pollOfEvent[eventId] then
			rollSafely(pollById[pollOfEvent[eventId]])
		end
	end
end

-- -----------------------------------------------------------------------------------------
-- GM command (text after /botvotes): a list of reply lines
-- -----------------------------------------------------------------------------------------
local function statusLine(poll)
	local chance, now = chanceOf(poll), os.time()
	local shares = {}
	for _, option in ipairs(optionsOf(poll)) do
		shares[#shares + 1] = string.format("%s:%.1f%%", option.id, option.chance * 100)
	end
	local from, to = poll.window()
	local open = from and now >= from and now < to
	local done = kv.scoped("bot-votes"):get(poll.id)
	return string.format(
		"%s %s chance=%s%%/min (%.1f a day) rolled=%s count=%s tally=%s shares=%s",
		poll.id,
		chance <= 0 and "off" or open and "open" or "closed",
		tostring(chance),
		chance * 14.4,
		done and os.date("%Y-%m-%d %H:%M:%S", done) or "-",
		open and os.date("%Y-%m-%d %H:%M", from) .. ".." .. os.date("%Y-%m-%d %H:%M", to) or "-",
		open and poll.tally() or "-",
		table.concat(shares, ",")
	)
end

local function amount(text)
	local n = tonumber(text or "")
	return n and n >= 1 and n <= GM_MAX and math.floor(n) or nil
end

local function run(text)
	local args = {}
	for word in text:lower():gmatch("%S+") do
		args[#args + 1] = word
	end
	local command = args[1] or "status"
	if command == "status" then
		local lines = { "simulated bot votes: " .. (enabled() and "on" or "off (botVotesEnable)") }
		for _, poll in ipairs(polls) do
			if not args[2] or args[2] == poll.id then
				lines[#lines + 1] = statusLine(poll)
			end
		end
		return lines
	end

	local ids = {}
	for _, poll in ipairs(polls) do
		ids[#ids + 1] = poll.id
	end
	local usage = { "usage: status [poll] | roll <poll> <minutes> | cast <poll> <n> | add <poll> <option> <n>; polls: " .. table.concat(ids, ", ") }
	local poll = pollById[args[2] or ""]
	if not poll or not (command == "roll" or command == "cast" or command == "add") then
		return usage
	end
	local from, to = poll.window()
	if not from or os.time() < from or os.time() >= to then
		return { poll.id .. " is closed" }
	end
	local n = amount(args[command == "add" and 4 or 3])
	if not n then
		return usage
	end
	local hits, votes = n, nil
	if command == "add" then
		local known = {}
		for _, option in ipairs(optionsOf(poll)) do
			known[#known + 1] = option.id
		end
		if not table.contains(known, args[3]) then
			return { "options of " .. poll.id .. ": " .. table.concat(known, ", ") }
		end
		votes = { [args[3]] = poll.add(args[3], n) }
	else
		hits = command == "roll" and hitsIn(n, chanceOf(poll) / 100) or n
		votes = vote(poll, hits)
	end
	return { string.format("%s %s %d: hits=%d options=%s tally=%s", command, poll.id, n, hits, optionText(poll, votes), poll.tally()) }
end

--- Runs a GM command ("status", "roll oramond 600", ...); every reply line is logged too.
---@param text string
---@return table lines
function BotVotes.command(text)
	local lines = run(text)
	for _, line in ipairs(lines) do
		log(line)
	end
	return lines
end

-- -----------------------------------------------------------------------------------------
-- Start and tick
-- -----------------------------------------------------------------------------------------
local startup = GlobalEvent("BotVotesStartup")
function startup.onStartup()
	if not enabled() then
		BotLog.info("[BOT_VOTES] off (botVotesEnable)")
		return true
	end
	local chances = {}
	for _, poll in ipairs(polls) do
		optionsOf(poll) -- reports mistakes in config.lua at the start
		chances[#chances + 1] = string.format("%s=%s%%", poll.id, tostring(chanceOf(poll)))
	end
	BotLog.info("[BOT_VOTES] on, chance per minute: {}", table.concat(chances, " "))
	return true
end
startup:register()

local tick = GlobalEvent("BotVotes")
function tick.onThink(interval)
	for _, poll in ipairs(polls) do
		rollSafely(poll)
	end
	return true
end
tick:interval(MINUTE * 1000)
tick:register()
