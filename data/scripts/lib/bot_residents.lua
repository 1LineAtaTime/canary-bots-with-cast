-- ============================================================================
-- Residents ("Rookstayers"): low-level characters around the NPCs of Rookgaard, Dawnport and
-- Newhaven, on top of botPlayersOnline. botRookstayersPct says how many (config.lua).
--
-- This file owns their database rows and loads them; what they do is bot_resident.cpp.
--
-- * They have an account of their own, found by its name. It is ours only while its password field holds
--   the fixed text below, which is no password hash: nobody can log in to it. If a player owns an account
--   of that name, there are no residents and one warning says why.
-- * 20 ranks per island, the rank in a storage. The first N ranks are loaded, so a higher number adds
--   characters and never swaps them. The engine answers how many and which level a rank has.
-- * A start only repairs: missing ranks are created, a level that does not belong to its rank is set again.
--   Nothing is ever deleted. With no resident wanted, nothing is created at all.
--
-- Log: [RESIDENT]. Docs: BOT_SYSTEM_DOCS.md.
-- ============================================================================

BotResidents = BotResidents or {}

local ACCOUNT_NAME = "rookstayers"
local ACCOUNT_PASSWORD = "no-login:rookstayers"
local STORAGE_RANK = 22300001 -- bot_resident.cpp reads it
local RANKS = 20
local TOWNS = { 3, 2, 33 } -- Rookgaard, Dawnport, Newhaven
local ROOKGAARD, DAWNPORT = 3, 2
local LOAD_SLICE = 5 -- characters per 100 ms

-- Vocation of a rank on Dawnport and Newhaven (Rookgaard has none).
local VOCATIONS = { 4, 2, 1, 3, 4, 9, 1, 2, 4, 3, 1, 2, 9, 4, 3, 1, 2, 4, 3, 9 }

-- Citizen, hunter, mage, knight.
local FREE_LOOKS = { [0] = { 136, 137, 138, 139 }, [1] = { 128, 129, 130, 131 } }

-- What the vocation doors of Dawnport give: { female, male, head, body, legs, feet }.
local DAWNPORT_LOOKS = {
	[1] = { 138, 130, 95, 109, 112, 128 },
	[2] = { 138, 130, 95, 123, 9, 118 },
	[3] = { 137, 129, 95, 117, 98, 78 },
	[4] = { 139, 131, 95, 38, 94, 115 },
	[9] = { 1825, 1824, 95, 38, 94, 115 },
}

local F, M = 0, 1
-- Rank 1-20 of Rookgaard, Dawnport, Newhaven.
local NAMES = {
	{ "Toren Halewood", M }, { "Mirelle Ash", F }, { "Brannoc", M }, { "Halvik Stonehand", M }, { "Sella Brightwater", F },
	{ "Odrin Pell", M }, { "Kessa Thornby", F }, { "Little Penwick", M }, { "Garrun Oakshield", M }, { "Old Torvik", M },
	{ "Linna Greenhollow", F }, { "Dovin Marsh", M }, { "Edrik the Young", M }, { "Talia Reedwing", F }, { "Corben Slate", M },
	{ "Yorrik Vale", M }, { "Asmira", F }, { "Pim Barrelfoot", M }, { "Rowdan Dune", M }, { "Nessa Coldbrook", F },

	{ "Fenric Holloway", M }, { "Ysolde Marrow", F }, { "Kaelin Ember", M }, { "Orsola Wynn", F }, { "Brugar Tusk", M },
	{ "Sen Quietfoot", M }, { "Maelis Vance", F }, { "Wob Turnip", M }, { "Dagna Ironbraid", F }, { "Harrow Lindmoor", M },
	{ "Ilvane Frost", F }, { "Tibbert Crane", M }, { "Ronan Drift", M }, { "Zephira Moon", F }, { "Colm Arrowby", M },
	{ "Arvid Runeson", M }, { "Petra Willowmere", F }, { "Nibbs Candlewick", M }, { "Jorund Blackfen", M }, { "Shaila Lotus", F },

	{ "Marek Stormwell", M }, { "Elowen Birch", F }, { "Caspar Wick", M }, { "Dain Copperhill", M }, { "Hilde Barrowyn", F },
	{ "Tamsin Graye", F }, { "Ulric Pinehurst", M }, { "Button Merryweather", F }, { "Grimsby Holt", M }, { "Aldric Fenn", M },
	{ "Vesna Kolt", F }, { "Owyn Larkspur", M }, { "Bastan Quarry", M }, { "Lorelle Skye", F }, { "Joss Underbough", M },
	{ "Ivor Candleman", M }, { "Rhea Saltmarsh", F }, { "Jackdaw Timm", M }, { "Thorm Axewell", M }, { "Sunniva Gale", F },
}
-- Taken in this order for a name that somebody has already. Every one is two words, see namePicker.
local SPARE_NAMES = {
	{ "Alden Moorcroft", M }, { "Birgit Snowfell", F }, { "Cedric Loam", M }, { "Delia Firethorn", F }, { "Eamon Tidewell", M },
	{ "Fiora Nettle", F }, { "Gideon Ashby", M }, { "Hedda Riverstone", F }, { "Isak Greymantle", M }, { "Junia Marigold", F },
	{ "Kelwin Barrow", M }, { "Liv Hawthorne", F }, { "Merrik Stagg", M }, { "Nadia Swiftbrook", F }, { "Osric Wainwright", M },
	{ "Perla Duskfield", F }, { "Quentis Hollow", M }, { "Runa Silverleaf", F }, { "Stellan Craggs", M }, { "Thea Windmere", F },
	{ "Ubren Kettle", M }, { "Vilma Hearth", F }, { "Wendel Copse", M }, { "Xandra Reeve", F }, { "Yanek Brackwater", M },
	{ "Zita Mossgrove", F }, { "Anselm Rooker", M }, { "Brina Foxglove", F }, { "Conrad Mudd", M }, { "Dorthe Applewhite", F },
	{ "Emrik Shale", M }, { "Freda Lowtide", F }, { "Gunnar Peat", M }, { "Helka Sorrel", F }, { "Ingram Thistle", M },
	{ "Jonna Seabright", F }, { "Klaas Underhill", M }, { "Lotte Farrow", F }, { "Morten Hazel", M }, { "Nella Cragwood", F },
}

-- BotResidents.account: its id, once this run has found it to be ours. In the table, so that it outlives `/reload`.

function BotResidents.isResident(player)
	return BotResidents.account ~= nil and player ~= nil and player:getAccountId() == BotResidents.account
end

-- The bot accounts, for a query over the rows of all bots: "65000" or "65000,<ours>".
function BotResidents.botAccountsSql()
	return tostring(BOT_CONFIG.BOT_ACCOUNT_ID) .. (BotResidents.account and "," .. BotResidents.account or "")
end

-- After `Game.botReload()`: the new engine has to know them before they register again.
function BotResidents.afterReload()
	return BotResidents.account and Game.botCommand("_global", "resident account " .. BotResidents.account, "residents") or nil
end

local function askPlan(mainBots)
	local answer = tostring(Game.botCommand("_global", "resident plan " .. mainBots, "residents"))
	local count, levels, rare = answer:match("^count=(%d+) levels=([%d,]+) rare=(%S+)$")
	if not count then
		return nil, answer
	end
	local plan = { count = tonumber(count), levels = {}, rare = {} }
	for level in levels:gmatch("%d+") do
		plan.levels[#plan.levels + 1] = tonumber(level)
	end
	for town, low, high in rare:gmatch("(%d+):(%d+)%-(%d+)") do
		plan.rare[tonumber(town)] = { tonumber(low), tonumber(high) }
	end
	return plan
end

-- The account, created if there is none. nil = the name belongs to somebody else.
local function ensureAccount()
	local query = "SELECT `id`, `password` FROM `accounts` WHERE `name` = " .. db.escapeString(ACCOUNT_NAME)
	local result = db.storeQuery(query)
	if not result then
		db.query("INSERT INTO `accounts` (`name`, `password`, `email`, `type`, `creation`) VALUES (" .. db.escapeString(ACCOUNT_NAME) .. ", " .. db.escapeString(ACCOUNT_PASSWORD) .. ", '', 1, " .. os.time() .. ")")
		result = db.storeQuery(query)
		if not result then
			return nil, "the account could not be created"
		end
	end
	local id, password = Result.getNumber(result, "id"), Result.getString(result, "password")
	Result.free(result)
	if password ~= ACCOUNT_PASSWORD then
		return nil, "the account '" .. ACCOUNT_NAME .. "' belongs to somebody else"
	end
	return id
end

local function readRows(accountId)
	local rows = {}
	local result = db.storeQuery("SELECT p.`id`, p.`name`, p.`town_id`, p.`vocation`, p.`level`, COALESCE(s.`value`, 0) AS `rank` FROM `players` p"
		.. " LEFT JOIN `player_storage` s ON s.`player_id` = p.`id` AND s.`key` = " .. STORAGE_RANK
		.. " WHERE p.`account_id` = " .. accountId .. " AND p.`deletion` = 0 ORDER BY p.`id`")
	if not result then
		return rows
	end
	repeat
		rows[#rows + 1] = {
			id = Result.getNumber(result, "id"),
			name = Result.getString(result, "name"),
			town = Result.getNumber(result, "town_id"),
			vocation = Result.getNumber(result, "vocation"),
			level = Result.getNumber(result, "level"),
			rank = Result.getNumber(result, "rank"),
		}
	until not Result.next(result)
	Result.free(result)
	return rows
end

-- Rows by town and rank. A row without a rank (the server died between the two inserts) takes a free one.
local function byRank(rows)
	local places = {}
	for _, town in ipairs(TOWNS) do
		places[town] = {}
	end
	local without = {}
	for _, row in ipairs(rows) do
		local place = places[row.town]
		if place then
			if row.rank >= 1 and row.rank <= RANKS and not place[row.rank] then
				place[row.rank] = row
			else
				without[#without + 1] = row
			end
		end
	end
	local values = {}
	for _, row in ipairs(without) do
		for rank = 1, RANKS do
			if not places[row.town][rank] then
				places[row.town][rank], row.rank = row, rank
				values[#values + 1] = string.format("(%d, %d, %d)", row.id, STORAGE_RANK, rank)
				break
			end
		end
	end
	if #values > 0 then
		db.query("INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES " .. table.concat(values, ",") .. " ON DUPLICATE KEY UPDATE `value` = VALUES(`value`)")
	end
	return places
end

local function wantedVocation(town, rank, level)
	if town == ROOKGAARD or (town == DAWNPORT and level < 2) then
		return 0
	end
	return VOCATIONS[rank]
end

-- Health, mana, capacity: +5/+5/+10 per level up to level 8, then what the vocation gives.
local GAINS = { [0] = { 5, 5, 10 }, [1] = { 5, 30, 10 }, [2] = { 5, 30, 10 }, [3] = { 10, 15, 20 }, [4] = { 15, 5, 25 }, [9] = { 10, 10, 25 } }
local function bodyFor(vocation, level)
	local low, high, gain = math.min(level, 8) - 1, math.max(level - 8, 0), GAINS[vocation]
	return 150 + low * 5 + high * gain[1], 55 + low * 5 + high * gain[2], 400 + low * 10 + high * gain[3]
end

-- Fist, club, sword, axe, distance, shielding, fishing, magic: beginner values, the same at every start.
local function skillsFor(vocation, level, rank)
	local s = { 10, 10, 10, 10, 10, 10, 10 + rank % 6 }
	local trained = math.min(25, 10 + level + rank % 4)
	if vocation == 3 then
		s[5] = trained
	elseif vocation == 9 then
		s[1] = trained
	elseif vocation == 0 or vocation == 4 then
		s[2 + rank % 3] = trained
	end
	s[6] = math.min(22, 10 + math.floor(level * 3 / 4))
	local magic = (vocation == 1 or vocation == 2) and math.min(4, math.floor(level / 2)) or (vocation == 3 or vocation == 9) and math.min(2, math.floor(level / 4)) or 0
	return s, magic
end

local function levelIsRight(plan, town, rank, level)
	local wanted = plan.levels[rank]
	if wanted > 0 then
		return level == wanted
	end
	return level >= plan.rare[town][1] and level <= plan.rare[town][2]
end

local function levelFor(plan, town, rank)
	local wanted = plan.levels[rank]
	return wanted > 0 and wanted or math.random(plan.rare[town][1], plan.rare[town][2])
end

local STAT_COLUMNS = { "level", "experience", "vocation", "health", "healthmax", "mana", "manamax", "cap", "maglevel",
	"skill_fist", "skill_club", "skill_sword", "skill_axe", "skill_dist", "skill_shielding", "skill_fishing" }
local function statValues(town, rank, level)
	local vocation = wantedVocation(town, rank, level)
	local health, mana, cap = bodyFor(vocation, level)
	local skills, magic = skillsFor(vocation, level, rank)
	local values = { level, string.format("%.0f", BotPool.experienceFor(level)), vocation, health, health, mana, mana, cap, magic }
	for _, skill in ipairs(skills) do
		values[#values + 1] = skill
	end
	return values, vocation
end

local function relevel(plan, town, rank, row)
	local level = levelFor(plan, town, rank)
	local values = statValues(town, rank, level)
	local sets = {}
	for i, column in ipairs(STAT_COLUMNS) do
		sets[i] = "`" .. column .. "` = " .. values[i]
	end
	db.query("UPDATE `players` SET " .. table.concat(sets, ", ") .. " WHERE `id` = " .. row.id)
	row.level = level
end

local function lookFor(town, rank, vocation, sex)
	local gate = town == DAWNPORT and DAWNPORT_LOOKS[vocation]
	if gate then
		return { gate[1 + sex], gate[3], gate[4], gate[5], gate[6] }
	end
	local kind = (town == DAWNPORT) and 1 or 1 + (rank * 3) % 4
	return { FREE_LOOKS[sex][kind], math.random(0, 132), math.random(0, 132), math.random(0, 132), math.random(0, 132) }
end

local function namePicker()
	local taken = {}
	local result = db.storeQuery("SELECT LOWER(`name`) AS `n` FROM `players`")
	if result then
		repeat
			taken[Result.getString(result, "n")] = true
		until not Result.next(result)
		Result.free(result)
	end
	local function take(name)
		local free = not taken[name[1]:lower()]
		taken[name[1]:lower()] = true
		return free and name or nil
	end
	return function(townIndex, rank)
		local own = take(NAMES[(townIndex - 1) * RANKS + rank])
		if own then
			return own
		end
		for _, spare in ipairs(SPARE_NAMES) do
			if take(spare) then
				return spare
			end
		end
		-- A second world needs all of them again: first and last names of two spare ones.
		for _, first in ipairs(SPARE_NAMES) do
			for _, last in ipairs(SPARE_NAMES) do
				local mixed = { first[1]:match("^%a+") .. " " .. last[1]:match("%a+$"), first[2] }
				if take(mixed) then
					return mixed
				end
			end
		end
	end
end

-- Creates the ranks that are missing, all 20 per island whatever the number loaded: one write, once.
local function createMissing(plan, accountId, places)
	local pickName
	local rows, rankOf = {}, {}
	for townIndex, town in ipairs(TOWNS) do
		for rank = 1, RANKS do
			if not places[town][rank] then
				pickName = pickName or namePicker()
				local name = pickName(townIndex, rank)
				if not name then
					BotLog.warn("[RESIDENT] no free name left for rank {} of town {}", rank, town)
				else
					local stats, vocation = statValues(town, rank, levelFor(plan, town, rank))
					local look = lookFor(town, rank, vocation, name[2])
					rows[#rows + 1] = "(" .. db.escapeString(name[1]) .. ", " .. accountId .. ", " .. town .. ", " .. name[2]
						.. ", " .. table.concat(look, ", ") .. ", " .. table.concat(stats, ", ") .. ", 31970, 32283, 7, '')"
					rankOf[name[1]] = rank
				end
			end
		end
	end
	if #rows == 0 then
		return 0
	end
	if not db.query("INSERT INTO `players` (`name`, `account_id`, `town_id`, `sex`, `looktype`, `lookhead`, `lookbody`, `looklegs`, `lookfeet`, `"
		.. table.concat(STAT_COLUMNS, "`, `") .. "`, `posx`, `posy`, `posz`, `conditions`) VALUES " .. table.concat(rows, ", ")) then
		return 0, "the characters could not be created"
	end
	local values = {}
	for _, row in ipairs(readRows(accountId)) do
		if rankOf[row.name] and row.rank == 0 then
			values[#values + 1] = string.format("(%d, %d, %d)", row.id, STORAGE_RANK, rankOf[row.name])
		end
	end
	if #values > 0 then
		db.query("INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES " .. table.concat(values, ","))
	end
	return #rows
end

-- Once per start, after the last bot has loaded.
function BotResidents.start(mainBots)
	local plan, planError = askPlan(mainBots)
	if not plan then
		BotLog.warn("[RESIDENT] none this run: {}", tostring(planError))
		return
	end
	if plan.count == 0 then
		BotLog.debug("[RESIDENT] none wanted ({} bots, botRookstayersPct)", mainBots)
		return
	end
	local accountId, accountError = ensureAccount()
	if not accountId then
		BotLog.warn("[RESIDENT] no residents on the starter islands: {}", accountError)
		return
	end
	local answer = tostring(Game.botCommand("_global", "resident account " .. accountId, "residents"))
	if answer:sub(1, 2) ~= "OK" then
		BotLog.warn("[RESIDENT] no residents on the starter islands: {}", answer)
		return
	end
	BotResidents.account = accountId

	local places = byRank(readRows(accountId))
	local created, createError = createMissing(plan, accountId, places)
	if createError then
		BotLog.warn("[RESIDENT] {}", createError)
	end
	if created > 0 then
		places = byRank(readRows(accountId))
	end

	local names, releveled = {}, 0
	for rank = 1, plan.count do
		for _, town in ipairs(TOWNS) do
			local row = places[town][rank]
			if row then
				if not levelIsRight(plan, town, rank, row.level) or row.vocation ~= wantedVocation(town, rank, row.level) then
					relevel(plan, town, rank, row)
					releveled = releveled + 1
				end
				names[#names + 1] = row.name
			end
		end
	end

	local loaded = 0
	local function slice(from)
		for i = from, math.min(from + LOAD_SLICE - 1, #names) do
			local ok, player = pcall(Game.loadBotPlayer, names[i])
			if ok and player then
				loaded = loaded + 1
				player:registerEvent("BotDeath")
			else
				BotLog.warn("[RESIDENT] '{}' did not load: {}", names[i], ok and "no player" or tostring(player))
			end
		end
		if from + LOAD_SLICE <= #names then
			addEvent(slice, 100, from + LOAD_SLICE)
		else
			BotLog.info("[RESIDENT] {} of {} residents loaded: {} per island, {} created, {} levels set again ({})", loaded, #names, plan.count, created, releveled, answer)
		end
	end
	slice(1)
end
