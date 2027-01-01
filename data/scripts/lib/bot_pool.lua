-- ============================================================================
-- Bot pool reconciliation: the bot characters in the DB follow config.lua.
--
--   botPoolSize  how many bot characters exist (the pool botPlayersOnline draws from)
--   botMinLevel  lowest bot level (clamped to 8..botMaxLevel)
--   botMaxLevel  highest bot level (clamped to botMinLevel..5000)
--
-- BotStartup calls BotPool.reconcile() before anything else touches the bots (visual reroll,
-- loading). It is synchronous and runs once per boot.
--
-- * Unchanged config = nothing written. The applied config is kept in bot_startup_config
--   (`pool_config` = "size:min:max"); a match costs one SELECT. On the first boot without a stored
--   value, the DEFAULT config adopts the pool as it is (only the value is stored), so an existing
--   install never changes. The defaults describe the shipped pool: its levels are LEVEL_TIERS below
--   exactly (tools/bot_population_generator/generate.py, the same table).
-- * Level shape: LEVEL_TIERS (997 slots, levels 8..1800) is scaled to N slots and into [min, max].
--   Bots are ranked by (level, id) and matched to the slots by quantile, so growing or shrinking
--   keeps every bot near its level; only a range change moves levels much. A re-levelled bot gets
--   level, experience, vocation (promoted at 20, base kept), health, mana and cap from the
--   generator's formulas. Skills stay flat 100. Gear follows on its own: the engine re-equips from
--   the level at every activation (equipBot).
-- * Shrink RETIRES bots: their rows stay (items, depot, house, guild, market offers, KV), they are
--   listed in bot_pool_retired and BotStartup never loads them -- the state every bot not picked by
--   botPlayersOnline is already in. The kept set is a stratified pick by level. Nothing is deleted.
-- * Grow restores retired bots first (stratified by level), then creates new ones: the players row
--   of an existing bot of the chosen base vocation, copied with a new id, a new name (a first name
--   and a surname of two existing bots, never an existing player name), the slot's level and the
--   formulas, the home temple as position and a clean state; outfits and mounts are copied from the
--   same bot. Base vocation and town are picked to keep the counts even.
--
-- Log: [BOT_POOL]. Docs: BOT_SYSTEM_DOCS.md §2.
-- ============================================================================

BotPool = {}

-- Keep in sync with tools/bot_population_generator/generate.py LEVEL_TIERS (idx_lo, idx_hi, lvl_lo, lvl_hi).
local LEVEL_TIERS = {
	{ 0, 49, 8, 99 },
	{ 50, 179, 100, 249 },
	{ 180, 369, 250, 499 },
	{ 370, 519, 500, 699 },
	{ 520, 659, 700, 899 },
	{ 660, 769, 900, 1099 },
	{ 770, 859, 1100, 1299 },
	{ 860, 919, 1300, 1499 },
	{ 920, 969, 1500, 1699 },
	{ 970, 996, 1700, 1800 },
}
local CANON_N, CANON_MIN, CANON_MAX = 997, 8, 1800
BotPool.DEFAULT_SIZE, BotPool.DEFAULT_MIN, BotPool.DEFAULT_MAX = CANON_N, CANON_MIN, CANON_MAX
local LEVEL_FLOOR, LEVEL_CEIL, POOL_CEIL = 8, 5000, 20000
local CONFIG_KEY = "pool_config"
local BASE_VOCS = { 1, 2, 3, 4, 9 } -- sorcerer, druid, paladin, knight, monk (generate.py BASE_VOCS)
local TOWN_FALLBACK = { 5, 6, 7, 8, 9, 10, 11, 13, 14, 15, 16, 17, 20, 22 } -- generate.py TOWN_IDS
local NAME_MAX_LEN = 20

local function clamp(v, lo, hi)
	if v < lo then
		return lo
	end
	if v > hi then
		return hi
	end
	return v
end

-- The configured pool, clamped.
function BotPool.config()
	local size = configManager.getNumber(configKeys.BOT_POOL_SIZE)
	local minL = configManager.getNumber(configKeys.BOT_MIN_LEVEL)
	local maxL = configManager.getNumber(configKeys.BOT_MAX_LEVEL)
	size = clamp(math.floor(size or CANON_N), 0, POOL_CEIL)
	minL = clamp(math.floor(minL or CANON_MIN), LEVEL_FLOOR, LEVEL_CEIL)
	maxL = clamp(math.floor(maxL or CANON_MAX), minL, LEVEL_CEIL)
	return size, minL, maxL
end

-- Level of slot i (0-based) of n, in [minL, maxL]. Integer arithmetic on exact doubles: slot i maps
-- to canonical position i * 996 / (n - 1) inside LEVEL_TIERS, then 8..1800 is scaled into the range.
-- At n = 997, 8..1800 this is generate.py level_for_index(i) exactly.
function BotPool.levelForSlot(i, n, minL, maxL)
	local den = math.max(1, n - 1)
	local num = (n > 1) and i * (CANON_N - 1) or 0
	local tier = LEVEL_TIERS[1]
	for k = #LEVEL_TIERS, 1, -1 do
		if LEVEL_TIERS[k][1] * den <= num then
			tier = LEVEL_TIERS[k]
			break
		end
	end
	local lo, hi, llo, lhi = tier[1], tier[2], tier[3], tier[4]
	local span = math.max(1, hi - lo)
	local l0 = clamp(llo + math.floor((num - lo * den) * (lhi - llo) / (den * span)), llo, lhi)
	return minL + math.floor((l0 - CANON_MIN) * (maxL - minL) / (CANON_MAX - CANON_MIN))
end

local function baseVocation(v)
	if v == 9 or v == 10 then
		return 9
	end
	if v < 1 then
		return 4
	end
	return ((v - 1) % 4) + 1
end

local function vocationFor(base, level)
	if base == 9 then
		return level >= 20 and 10 or 9
	end
	return level >= 20 and base + 4 or base
end

-- generate.py health_mana_cap / experience_for_level.
local function healthManaCap(base, l)
	if base == 9 then
		return 185 + (l - 1) * 10, 90 + (l - 1) * 10, 470 + (l - 1) * 25
	elseif base == 4 then
		return 185 + (l - 1) * 15, 90 + (l - 1) * 5, 470 + (l - 1) * 25
	elseif base == 3 then
		return 185 + (l - 1) * 10, 90 + (l - 1) * 15, 470 + (l - 1) * 20
	end
	return 185 + (l - 1) * 5, 90 + (l - 1) * 30, 470 + (l - 1) * 10
end

local function experienceFor(l)
	return math.floor(50 * (l * l * l - 6 * l * l + 17 * l - 12) / 3)
end
BotPool.experienceFor = experienceFor

-- Sorted 1-based indices of k evenly spread picks out of m.
local function stratified(m, k)
	local out = {}
	if k <= 0 or m <= 0 then
		return out
	end
	if k >= m then
		for i = 1, m do
			out[i] = i
		end
		return out
	end
	if k == 1 then
		out[1] = math.floor((m - 1) / 2) + 1
		return out
	end
	for j = 0, k - 1 do
		out[#out + 1] = math.floor(j * (m - 1) / (k - 1) + 0.5) + 1
	end
	return out
end

local function byLevelThenId(a, b)
	if a.level ~= b.level then
		return a.level < b.level
	end
	return a.id < b.id
end

local function tableExists(name)
	local r = db.storeQuery("SHOW TABLES LIKE " .. db.escapeString(name))
	if r then
		Result.free(r)
		return true
	end
	return false
end

local function ensureRetiredTable()
	return db.query([[CREATE TABLE IF NOT EXISTS `bot_pool_retired` (
		`player_id` INT NOT NULL,
		`retired_at` BIGINT NOT NULL DEFAULT 0,
		PRIMARY KEY (`player_id`),
		CONSTRAINT `bot_pool_retired_fk` FOREIGN KEY (`player_id`) REFERENCES `players` (`id`) ON DELETE CASCADE
	) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4]])
end
BotPool.ensureRetiredTable = ensureRetiredTable

local function readAppliedConfig()
	local r = db.storeQuery("SELECT `config_value` FROM `bot_startup_config` WHERE `config_key` = " .. db.escapeString(CONFIG_KEY))
	if not r then
		return nil
	end
	local v = Result.getString(r, "config_value")
	Result.free(r)
	return v
end

local function storeAppliedConfig(value)
	return db.query("INSERT INTO `bot_startup_config` (`config_key`, `config_value`) VALUES (" .. db.escapeString(CONFIG_KEY) .. ", " .. db.escapeString(value) .. ") ON DUPLICATE KEY UPDATE `config_value` = " .. db.escapeString(value))
end

local function loadBots()
	local bots = {}
	local r = db.storeQuery(
		"SELECT p.`id`, p.`name`, p.`level`, p.`vocation`, p.`town_id`, (r.`player_id` IS NOT NULL) AS `retired`"
			.. " FROM `players` p LEFT JOIN `bot_pool_retired` r ON r.`player_id` = p.`id`"
			.. " WHERE p.`account_id` = "
			.. BOT_CONFIG.BOT_ACCOUNT_ID
			.. " AND p.`deletion` = 0"
	)
	if not r then
		return bots
	end
	repeat
		bots[#bots + 1] = {
			id = Result.getNumber(r, "id"),
			name = Result.getString(r, "name"),
			level = Result.getNumber(r, "level"),
			vocation = Result.getNumber(r, "vocation"),
			town = Result.getNumber(r, "town_id"),
			retired = Result.getNumber(r, "retired") ~= 0,
		}
	until not Result.next(r)
	Result.free(r)
	return bots
end

local function inList(ids)
	local parts = {}
	for i, id in ipairs(ids) do
		parts[i] = tostring(id)
	end
	return table.concat(parts, ",")
end

local function retireBots(ids)
	if #ids == 0 then
		return true
	end
	local now = os.time()
	local rows = {}
	for i, id in ipairs(ids) do
		rows[i] = string.format("(%d, %d)", id, now)
	end
	return db.query("INSERT INTO `bot_pool_retired` (`player_id`, `retired_at`) VALUES " .. table.concat(rows, ",") .. " ON DUPLICATE KEY UPDATE `retired_at` = VALUES(`retired_at`)")
end

local function restoreBots(ids)
	if #ids == 0 then
		return true
	end
	return db.query("DELETE FROM `bot_pool_retired` WHERE `player_id` IN (" .. inList(ids) .. ")")
end

local function relevel(bot, level)
	local base = baseVocation(bot.vocation)
	local hp, mana, cap = healthManaCap(base, level)
	local voc = vocationFor(base, level)
	local ok = db.query(string.format(
		"UPDATE `players` SET `level` = %d, `experience` = %.0f, `vocation` = %d, `health` = %d, `healthmax` = %d, `mana` = %d, `manamax` = %d, `cap` = %d WHERE `id` = %d AND `account_id` = %d",
		level, experienceFor(level), voc, hp, hp, mana, mana, cap, bot.id, BOT_CONFIG.BOT_ACCOUNT_ID))
	if ok then
		bot.level, bot.vocation = level, voc
	end
	return ok
end

-- ---------------------------------------------------------------------------------------------
-- New bots
-- ---------------------------------------------------------------------------------------------

local function playerColumns()
	local cols = {}
	local r = db.storeQuery("SHOW COLUMNS FROM `players`")
	if not r then
		return cols
	end
	repeat
		cols[#cols + 1] = Result.getString(r, "Field")
	until not Result.next(r)
	Result.free(r)
	return cols
end

local function takenNames()
	local taken = {}
	local r = db.storeQuery("SELECT LOWER(`name`) AS `n` FROM `players`")
	if r then
		repeat
			taken[Result.getString(r, "n")] = true
		until not Result.next(r)
		Result.free(r)
	end
	return taken
end

-- First names and surnames of the existing two-word bot names.
local function nameParts(bots)
	local firsts, lasts = {}, {}
	for _, b in ipairs(bots) do
		local f, l = b.name:match("^(%a+) (%a+)$")
		if f then
			firsts[#firsts + 1] = f
			lasts[#lasts + 1] = l
		end
	end
	return firsts, lasts
end

local function newName(firsts, lasts, taken)
	if #firsts == 0 or #lasts == 0 then
		return nil
	end
	for _ = 1, 500 do
		local f, l = firsts[math.random(#firsts)], lasts[math.random(#lasts)]
		local name = f .. " " .. l
		if f ~= l and #name <= NAME_MAX_LEN and not taken[name:lower()] then
			taken[name:lower()] = true
			return name
		end
	end
	return nil
end

-- The ids new bots take: above the highest bot id, skipping any id in use.
local function freeIds(count)
	local out = {}
	if count <= 0 then
		return out
	end
	local start = 65001
	local r = db.storeQuery("SELECT COALESCE(MAX(`id`), 65000) + 1 AS `n` FROM `players` WHERE `account_id` = " .. BOT_CONFIG.BOT_ACCOUNT_ID)
	if r then
		start = math.max(start, Result.getNumber(r, "n"))
		Result.free(r)
	end
	local used = {}
	r = db.storeQuery(string.format("SELECT `id` FROM `players` WHERE `id` >= %d AND `id` < %d", start, start + count + 100000))
	if r then
		repeat
			used[Result.getNumber(r, "id")] = true
		until not Result.next(r)
		Result.free(r)
	end
	local id = start
	while #out < count do
		if not used[id] then
			out[#out + 1] = id
		end
		id = id + 1
	end
	return out
end

-- The least used value of `options` in `counts` (ties broken at random).
local function leastUsed(options, counts)
	local best, bestN = {}, math.huge
	for _, o in ipairs(options) do
		local n = counts[o] or 0
		if n < bestN then
			best, bestN = { o }, n
		elseif n == bestN then
			best[#best + 1] = o
		end
	end
	return best[math.random(#best)]
end

local function createBot(ctx, id, name, level, base, town, template)
	local hp, mana, cap = healthManaCap(base, level)
	local voc = vocationFor(base, level)
	local tx, ty, tz = 0, 0, 0
	local t = Town(town)
	if t then
		local tp = t:getTemplePosition()
		tx, ty, tz = tp.x, tp.y, tp.z
	end
	local overrides = {
		id = tostring(id),
		name = db.escapeString(name),
		level = tostring(level),
		vocation = tostring(voc),
		health = tostring(hp),
		healthmax = tostring(hp),
		experience = string.format("%.0f", experienceFor(level)),
		mana = tostring(mana),
		manamax = tostring(mana),
		manaspent = "0",
		cap = tostring(cap),
		town_id = tostring(town),
		posx = tostring(tx),
		posy = tostring(ty),
		posz = tostring(tz),
		conditions = "''",
		lastlogin = "0",
		lastip = "0",
		lastlogout = "0",
		skull = "0",
		skulltime = "0",
		onlinetime = "0",
		deletion = "0",
		save = "1",
		charbazaar = "0",
		is_locked = "0",
	}
	local cols, exprs = {}, {}
	for _, c in ipairs(ctx.columns) do
		cols[#cols + 1] = "`" .. c .. "`"
		exprs[#exprs + 1] = overrides[c] or ("`" .. c .. "`")
	end
	if not db.query("INSERT INTO `players` (" .. table.concat(cols, ", ") .. ") SELECT " .. table.concat(exprs, ", ") .. " FROM `players` WHERE `id` = " .. template) then
		return false
	end
	if ctx.ownershipTables then
		db.query(string.format("INSERT IGNORE INTO `player_outfits` (`player_id`, `outfit_id`, `addons`) SELECT %d, `outfit_id`, `addons` FROM `player_outfits` WHERE `player_id` = %d", id, template))
		db.query(string.format("INSERT IGNORE INTO `player_mounts` (`player_id`, `mount_id`) SELECT %d, `mount_id` FROM `player_mounts` WHERE `player_id` = %d", id, template))
	else
		-- Canary: outfit / mount ownership lives in the reserved storage ranges (generate.py).
		db.query(string.format("INSERT IGNORE INTO `player_storage` (`player_id`, `key`, `value`) SELECT %d, `key`, `value` FROM `player_storage` WHERE `player_id` = %d AND `key` BETWEEN 10001000 AND 10002011", id, template))
	end
	return true
end

-- ---------------------------------------------------------------------------------------------
-- Reconcile
-- ---------------------------------------------------------------------------------------------

-- The bots' account must be premium: most attack spells are premium spells, and the server only looks at
-- `lastday`, the end of the premium time. Once that day has passed the server also sets `premdays` to 0.
BotPool.PREMIUM_END = 4102444800 -- 2100-01-01

function BotPool.ensurePremium()
	local id = BOT_CONFIG.BOT_ACCOUNT_ID
	local r = db.storeQuery("SELECT `lastday` FROM `accounts` WHERE `id` = " .. id)
	if not r then
		return false
	end
	local lastDay = Result.getNumber(r, "lastday")
	Result.free(r)
	if lastDay >= BotPool.PREMIUM_END then
		return true
	end
	local now = os.time()
	local ok = db.query(string.format("UPDATE `accounts` SET `lastday` = %d, `premdays` = %d WHERE `id` = %d", BotPool.PREMIUM_END, math.floor((BotPool.PREMIUM_END - now) / 86400), id))
	if ok then
		BotLog.info("[BOT_POOL] the bot account's premium time ended {}: moved to 2100", lastDay > 0 and os.date("%Y-%m-%d", lastDay) or "(no date)")
	else
		BotLog.error("[BOT_POOL] could not move the end of the bot account's premium time: bots may miss premium spells")
	end
	return ok
end

function BotPool.reconcile()
	local t0 = Game.monotonicMs()
	if not ensureRetiredTable() then
		BotLog.error("[BOT_POOL] could not create bot_pool_retired: pool left as it is")
		return false
	end
	local size, minL, maxL = BotPool.config()
	local applied = string.format("%d:%d:%d", size, minL, maxL)
	local stored = readAppliedConfig()
	if stored == applied then
		BotLog.debug("[BOT_POOL] unchanged size={} min={} max={} (nothing written)", size, minL, maxL)
		return true
	end
	if stored == nil and size == CANON_N and minL == CANON_MIN and maxL == CANON_MAX then
		storeAppliedConfig(applied)
		BotLog.info("[BOT_POOL] adopted the existing pool with the default config size={} min={} max={} (no bot changed)", size, minL, maxL)
		return true
	end

	local all = loadBots()
	local active, retired = {}, {}
	for _, b in ipairs(all) do
		if b.retired then
			retired[#retired + 1] = b
		else
			active[#active + 1] = b
		end
	end
	table.sort(active, byLevelThenId)
	table.sort(retired, byLevelThenId)
	local before = #active
	local nRetired, nRestored, nCreated, nRelevel, nFailed = 0, 0, 0, 0, 0

	if size < #active then
		local keep = {}
		for _, idx in ipairs(stratified(#active, size)) do
			keep[idx] = true
		end
		local kept, gone = {}, {}
		for idx, b in ipairs(active) do
			if keep[idx] then
				kept[#kept + 1] = b
			else
				gone[#gone + 1] = b.id
			end
		end
		if not retireBots(gone) then
			BotLog.error("[BOT_POOL] retiring {} bots failed: pool left as it is", #gone)
			return false
		end
		active, nRetired = kept, #gone
	elseif size > #active and #retired > 0 then
		local back = {}
		for _, idx in ipairs(stratified(#retired, math.min(size - #active, #retired))) do
			back[#back + 1] = retired[idx]
		end
		local ids = {}
		for i, b in ipairs(back) do
			ids[i] = b.id
			active[#active + 1] = b
		end
		if not restoreBots(ids) then
			BotLog.error("[BOT_POOL] restoring {} retired bots failed: pool left as it is", #ids)
			return false
		end
		nRestored = #ids
		table.sort(active, byLevelThenId)
	end

	-- Slots: every kept bot takes the slot at its quantile; the free slots are the new bots.
	local m = #active
	local used = {}
	for r, b in ipairs(active) do
		local slot
		if m == size then
			slot = r - 1
		elseif m == 1 then
			slot = math.floor((size - 1) / 2)
		else
			slot = math.floor((r - 1) * (size - 1) / (m - 1) + 0.5)
		end
		used[slot] = true
		local level = BotPool.levelForSlot(slot, size, minL, maxL)
		if level ~= b.level then
			if relevel(b, level) then
				nRelevel = nRelevel + 1
			else
				nFailed = nFailed + 1
			end
		end
	end

	local freeSlots = {}
	for s = 0, size - 1 do
		if not used[s] then
			freeSlots[#freeSlots + 1] = s
		end
	end
	if #freeSlots > 0 then
		local ctx = { columns = playerColumns(), ownershipTables = tableExists("player_outfits") }
		local taken = takenNames()
		local firsts, lasts = nameParts(all)
		local templates, anyTemplate = {}, {}
		local vocCount, townCount, townSet, towns = {}, {}, {}, {}
		for _, b in ipairs(all) do
			local base = baseVocation(b.vocation)
			templates[base] = templates[base] or {}
			table.insert(templates[base], b.id)
			anyTemplate[#anyTemplate + 1] = b.id
			if not townSet[b.town] and Town(b.town) then
				townSet[b.town] = true
				towns[#towns + 1] = b.town
			end
		end
		for _, b in ipairs(active) do
			local base = baseVocation(b.vocation)
			vocCount[base] = (vocCount[base] or 0) + 1
			townCount[b.town] = (townCount[b.town] or 0) + 1
		end
		if #towns == 0 then
			towns = TOWN_FALLBACK
		end
		table.sort(towns)
		local ids = freeIds(#freeSlots)
		if #anyTemplate == 0 or #ctx.columns == 0 then
			BotLog.error("[BOT_POOL] cannot create {} bots: no existing bot to copy the character row from", #freeSlots)
			nFailed = nFailed + #freeSlots
		else
			for i, slot in ipairs(freeSlots) do
				local name = newName(firsts, lasts, taken)
				if not name then
					BotLog.error("[BOT_POOL] ran out of unique names after {} new bots", nCreated)
					nFailed = nFailed + (#freeSlots - i + 1)
					break
				end
				local level = BotPool.levelForSlot(slot, size, minL, maxL)
				local base = leastUsed(BASE_VOCS, vocCount)
				local town = leastUsed(towns, townCount)
				local pool = templates[base] or anyTemplate
				if not templates[base] then
					base = baseVocation(0) -- no bot of that vocation to copy: knight
				end
				local template = pool[math.random(#pool)]
				if createBot(ctx, ids[i], name, level, base, town, template) then
					nCreated = nCreated + 1
					vocCount[base] = (vocCount[base] or 0) + 1
					townCount[town] = (townCount[town] or 0) + 1
				else
					nFailed = nFailed + 1
					BotLog.error("[BOT_POOL] creating bot '{}' (id {}) failed", name, ids[i])
				end
			end
		end
	end

	local after = m + nCreated
	if nFailed == 0 then
		storeAppliedConfig(applied)
	end
	BotLog.info(
		"[BOT_POOL] reconciled size={} min={} max={} (was {}): pool {} -> {} | retired={} restored={} created={} relevelled={} failed={} | {} ms",
		size, minL, maxL, stored or "none", before, after, nRetired, nRestored, nCreated, nRelevel, nFailed, Game.monotonicMs() - t0)
	if nFailed > 0 then
		BotLog.warn("[BOT_POOL] {} step(s) failed: the config is not marked applied, the next boot reconciles again", nFailed)
	end
	return nFailed == 0
end
