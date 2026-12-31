-- ============================================================================
-- Bot Manager -- Load bots on startup
-- Bots load at their last saved position (players.posx/y/z from normal server save).
-- Inactive bots are truly offline — removed from the world when deactivated.
-- Use /cavebot <name> active|inactive to control bots.
-- ============================================================================

-- Staging position — kept as fallback for brand-new bots with no prior loginPosition.
-- INACTIVE_STAGING_POS is no longer used as the "home" for inactive bots.
-- local INACTIVE_STAGING_POS = Position(31970, 32283, 7)

-- Quest/access storages (wagons, shrines, levers, teleports). Applied to each bot right after
-- Game.loadBotPlayer succeeds (#57). They used to be set in one pass over BotPlayers two seconds
-- after the LAST bot loaded (~50 s at 500 bots), and a bot that hibernated in between had already
-- left BotPlayers: it kept the same Player object in the hibernation pool, without the storages.
-- #83: the table now lives in data/bot/authored/bot_storages.csv, level- and vocation-gated
-- (data/scripts/lib/bot_storages.lua). Idea and shape from dandpb/canary-bots-with-cast
-- 9e37f3032e (initializeBotQuestAccess).
local questAccessCount = 0
local questAccessFailures = 0
local questAccessApplied, questAccessGated = 0, 0
local function initializeBotQuestAccess(player)
	local applied, gated = BotStorages.apply(player)
	questAccessApplied = questAccessApplied + applied
	questAccessGated = questAccessGated + gated
	questAccessCount = questAccessCount + 1
end

-- The rows of the bots in players_online, asleep or awake: the website and the client's login screen count
-- that table. The core leaves bot rows alone (Player::onCreatureAppear), so with
-- botPlayersShowAsOnline = false there are none. Async: the dispatcher never waits for it.
local onlineRows -- the guids of the last write, in order
local botsLoading = false

local function writeOnlineRows(guids)
	if not configManager.getBoolean(configKeys.BOT_PLAYERS_SHOW_AS_ONLINE) then
		return
	end
	table.sort(guids, function(a, b) return tonumber(a) < tonumber(b) end)
	onlineRows = table.concat(guids, ",")
	db.botAsyncQuery(string.format(
		"DELETE FROM `players_online` WHERE `player_id` IN (SELECT `id` FROM `players` WHERE `account_id` IN (%s)%s)%s",
		BotResidents.botAccountsSql(), BotWorldSql(), #guids > 0 and " AND `player_id` NOT IN (" .. onlineRows .. ")" or ""))
	if #guids > 0 then
		local rows = {}
		for _, guid in ipairs(guids) do
			table.insert(rows, "(" .. guid .. BotWorldVal() .. ")")
		end
		db.botAsyncQuery("INSERT IGNORE INTO `players_online` (`player_id`" .. BotWorldCol() .. ") VALUES " .. table.concat(rows, ","))
	end
	BotLog.debug("[BotManager] Synced " .. #guids .. " bot rows to players_online (async)")
end

-- Startup: load all bot players from database
local botStartup = GlobalEvent("BotStartup")

function botStartup.onStartup()
	-- Clear stale cast_broadcasters from previous run/crash. Runs even with bots disabled:
	-- human casts lost at shutdown or in a crash rely on it (CastPublisher, issue #13).
	db.query("DELETE FROM `cast_broadcasters` WHERE 1 = 1" .. BotWorldGuidSql("`player_id`"))

	if BOT_CONFIG.MASTER_DISABLE then
		BotLog.warn("[BotManager] MASTER_DISABLE=true — bot startup skipped (lag-investigation Test 1)")
		return true
	end
	BotLog.setBotsLoaded(false)
	BotLog.info("[BotManager] Starting bot system...")

	-- The bot characters in the DB follow botPoolSize / botMinLevel / botMaxLevel (bot_pool.lua).
	-- First, so the reroll below and the load see the reconciled pool. Unchanged config = no write.
	BotPool.reconcile()

	-- BOT_LIVENESS_PACK Phase C.1: visual-identity reroll. Every server restart
	-- shuffles each bot's looktype + addons + colors + mount + mount colors.
	-- Bots ALREADY own the full catalog (mounts + outfits via player_storage seeded
	-- by tools/bot_population_generator/generate.py) — these UPDATEs just pick a
	-- different row from the owned set. Runs BEFORE Game.loadBotPlayer below so
	-- the in-memory Player object reads the fresh values on load. ~3 sync queries,
	-- ~150ms total blocking time (negligible vs the rest of startup).
	-- Only triggers at GLOBALEVENT_STARTUP — /cavebot reload does NOT hit this
	-- path (it goes through createBotEngine + bot re-registration without touching
	-- this onStartup), which matches the user's "reroll every daily restart" intent.
	if configManager.getBoolean(configKeys.BOT_PERSONALITY_REROLL_ON_RESTART) then
		BotLog.info("[BotManager] Rerolling visual identity (looktype + addons + colors + mount) for all bots...")
		-- Crystal Server keeps outfit / mount ownership in `player_outfits` / `player_mounts` and the
		-- selected mount in `players.currentmount` (the 29_crystal_outfits_mounts part of database/bots/crystal_bots.sql converts
		-- the Canary storage rows); Canary keeps them in reserved player_storage ranges.
		local ownershipTables = false
		local tablesResult = db.storeQuery("SHOW TABLES LIKE 'player_outfits'")
		if tablesResult then
			ownershipTables = true
			Result.free(tablesResult)
		end
		if ownershipTables then
			-- 1. A random OWNED outfit per bot, random addons (as below).
			db.query([[
				UPDATE players p
				INNER JOIN (
					SELECT player_id, outfit_id,
					       ROW_NUMBER() OVER (PARTITION BY player_id ORDER BY RAND()) AS rn
					  FROM player_outfits
				) o ON p.id = o.player_id AND o.rn = 1
				   SET p.looktype = o.outfit_id,
				       p.lookaddons = FLOOR(RAND() * 4)
				 WHERE p.account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID .. BotWorldSql("p.`world_id`"))
		else
			-- 1. Pick a random OWNED outfit (lookType<<16|addons) per bot from player_storage.
			--    MySQL 8.0 window function — runs in <100ms for ~123k storage rows.
			db.query([[
				UPDATE players p
				INNER JOIN (
					SELECT player_id, value,
					       ROW_NUMBER() OVER (PARTITION BY player_id ORDER BY RAND()) AS rn
					  FROM player_storage
					 WHERE `key` BETWEEN 10001001 AND 10001500
				) s ON p.id = s.player_id AND s.rn = 1
				   SET p.looktype = FLOOR(s.value / 65536),
				       p.lookaddons = FLOOR(RAND() * 4)
				 WHERE p.account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID .. BotWorldSql("p.`world_id`"))
		end
		-- 2. Randomize the four outfit-color bytes + four mount-color bytes (palette 0..132).
		db.query([[
			UPDATE players SET
			  lookbody      = FLOOR(RAND() * 133),
			  lookfeet      = FLOOR(RAND() * 133),
			  lookhead      = FLOOR(RAND() * 133),
			  looklegs      = FLOOR(RAND() * 133),
			  lookmountbody = FLOOR(RAND() * 133),
			  lookmountfeet = FLOOR(RAND() * 133),
			  lookmounthead = FLOOR(RAND() * 133),
			  lookmountlegs = FLOOR(RAND() * 133)
			WHERE account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID .. BotWorldSql())
		if ownershipTables then
			-- 3. A random OWNED mount as the current mount (see the storage branch for mountChancePct).
			db.query([[
				UPDATE players p
				INNER JOIN (
					SELECT player_id, mount_id,
					       ROW_NUMBER() OVER (PARTITION BY player_id ORDER BY RAND()) AS rn
					  FROM player_mounts
				) m ON p.id = m.player_id AND m.rn = 1
				   SET p.currentmount = m.mount_id
				 WHERE p.account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID .. BotWorldSql("p.`world_id`"))
		else
			-- 3. Pick a random mount id 1..235 as the current mount. mountChancePct (in
			--    bot_engine.cpp activateBot) decides whether the bot is actually mounted.
			db.query([[
				UPDATE player_storage ps
				INNER JOIN players p ON p.id = ps.player_id
				   SET ps.value = FLOOR(1 + RAND() * 235)
				 WHERE p.account_id = ]] .. BOT_CONFIG.BOT_ACCOUNT_ID .. BotWorldSql("p.`world_id`") .. [[
				   AND ps.`key` = 10002011]])
		end
		BotLog.info("[BotManager] Visual identity reroll complete.")
	end

	-- Ensure staging tile exists for brand-new bots that have no prior loginPosition
	Game.createTile(Position(31970, 32283, 7), true)

	-- Query all bot characters ordered by level, then id. We fetch all then stratify in Lua so any
	-- TARGET_ONLINE < total still covers the full level/vocation range (otherwise LIMIT N would clip
	-- to the lowest-level slice). The seeded pool has levels rising with the id, so this is the old
	-- id order there; bots created (bot_pool.lua) carry higher ids at any level. Bots retired
	-- by a smaller botPoolSize (bot_pool_retired) are never loaded.
	local query = "SELECT `id`, `name` FROM `players` WHERE `account_id` = " .. BOT_CONFIG.BOT_ACCOUNT_ID
		.. " AND `deletion` = 0" .. BotWorldSql()
		.. " AND `id` NOT IN (SELECT `player_id` FROM `bot_pool_retired`) ORDER BY `level` ASC, `id` ASC"

	local resultId = db.storeQuery(query)

	if not resultId then
		BotLog.warn("[BotManager] No bot players found in database (account_id=" ..
			BOT_CONFIG.BOT_ACCOUNT_ID .. ")")
		return true
	end

	local allBotNames, botIds = {}, {}
	repeat
		local name = Result.getString(resultId, "name")
		table.insert(allBotNames, name)
		botIds[name] = Result.getNumber(resultId, "id")
	until not Result.next(resultId)
	Result.free(resultId)

	-- Stratified selection: evenly-spaced indices across [1, total] so we get diverse levels
	-- + vocations regardless of TARGET_ONLINE. Deterministic across restarts so
	-- bot_state_persistence rows stay coherent.
	local total = #allBotNames
	local target = BOT_CONFIG.TARGET_ONLINE
	local botNames = {}

	-- 2026-05-28 test override: when target == 1 AND BOT_CONFIG.SINGLE_BOT_NAME is set,
	-- load that specific bot (useful for isolated cast-watch perf testing on a chosen
	-- high-level character rather than the lowest-id bot stratification picker would return).
	if target == 1 and BOT_CONFIG.SINGLE_BOT_NAME and BOT_CONFIG.SINGLE_BOT_NAME ~= "" then
		local found = false
		for _, n in ipairs(allBotNames) do
			if n == BOT_CONFIG.SINGLE_BOT_NAME then
				table.insert(botNames, n)
				found = true
				break
			end
		end
		if not found then
			BotLog.warn("[BotManager] SINGLE_BOT_NAME '" .. BOT_CONFIG.SINGLE_BOT_NAME ..
				"' not in DB; falling back to stratified pick")
		end
	end

	if #botNames == 0 then
		if target >= total then
			botNames = allBotNames
		else
			for i = 0, target - 1 do
				local idx = math.floor(i * total / target) + 1
				table.insert(botNames, allBotNames[idx])
			end
		end

		-- 2026-05-28 extension: when target > 1 AND SINGLE_BOT_NAME is set, ensure the
		-- named bot is in the picked set. If missing, replace the last entry with it.
		-- Keeps the stratified diversity while guaranteeing the cast-watched bot is loaded.
		if target > 1 and BOT_CONFIG.SINGLE_BOT_NAME and BOT_CONFIG.SINGLE_BOT_NAME ~= "" then
			local already = false
			for _, n in ipairs(botNames) do
				if n == BOT_CONFIG.SINGLE_BOT_NAME then already = true; break end
			end
			if not already then
				-- Verify the named bot exists in DB
				local existsInDB = false
				for _, n in ipairs(allBotNames) do
					if n == BOT_CONFIG.SINGLE_BOT_NAME then existsInDB = true; break end
				end
				if existsInDB then
					botNames[#botNames] = BOT_CONFIG.SINGLE_BOT_NAME
					BotLog.debug("[BotManager] Forced inclusion of '" .. BOT_CONFIG.SINGLE_BOT_NAME ..
						"' replacing last stratified pick")
				else
					BotLog.warn("[BotManager] SINGLE_BOT_NAME '" .. BOT_CONFIG.SINGLE_BOT_NAME ..
						"' not in DB; using stratified pick as-is")
				end
			end
		end
	end

	BotLog.info("[BotManager] Found " .. total .. " bots in database, loading "
		.. #botNames .. " (stratified across level/vocation) as INACTIVE...")

	-- Adaptive startup pacing (adapted from dandpb's PR #3). Exactly one load event is pending
	-- at a time, scheduled only after the previous one finished, so a slow load (or a busy
	-- dispatcher) can never pile up a backlog of timers that all fire in the same cycle.
	-- Each event loads bots for up to STARTUP_SLICE_MS, then yields to the dispatcher. The yield
	-- starts at 100 ms (the addEvent floor) and rises to at most 1 s at 4x the measured
	-- pressure: how late the timer fired, or how far a single load ran past 100 ms. It then
	-- halves back toward the floor as the server catches up.
	-- A failed or erroring load is retried up to twice, 1 s apart, on the same slot; the
	-- end-of-load work below still runs exactly once, after the last slot's final attempt.
	local STARTUP_SLICE_MS, STARTUP_MIN_DELAY_MS, STARTUP_MAX_DELAY_MS = 500, 100, 1000
	local STARTUP_PRESSURE_MULT, STARTUP_BATCH_LOG = 4, 50
	local planned = #botNames
	local loadedCount, failedCount = 0, 0
	local loadedGuids = {} -- BotPlayers holds only the awake ones, and some sleep before the last one loaded
	local nextDelayMs = STARTUP_MIN_DELAY_MS
	local loadStartedAt = Game.monotonicMs()
	local maxLatenessMs, maxLoadMs = 0, 0

	-- Before the bots load: the client asks for the number once, when it starts. In an event, so that it
	-- runs after server_initialization.lua has emptied the table. With the time of day on, only as many as
	-- will log in; which ones is not known yet.
	botsLoading = true
	addEvent(function()
		local guids = {}
		for i = 1, Game.getOnlineBotTarget(#botNames) do
			table.insert(guids, tostring(botIds[botNames[i]]))
		end
		writeOnlineRows(guids)
	end, 100)

	local function finishLoading()
		-- Again with the bots that really loaded. With the time of day on, botOnlineRows does it.
		if Game.getOnlineBotTarget(#loadedGuids) == #loadedGuids then
			writeOnlineRows(loadedGuids)
		end
		botsLoading = false

		-- The residents of the starter islands, on top of these and counted by them.
		local residentsOk, residentsErr = pcall(BotResidents.start, loadedCount)
		if not residentsOk then
			BotLog.error("[RESIDENT] start failed: {}", tostring(residentsErr))
		end

		addEvent(function()
			-- Quest/access storages are set per bot right after its load (#57).
			BotLog.debug("[BOT_STORAGES] applied to bots={} rowsSet={} rowsGated={} (wagons, shrines, quests; level-gated)", questAccessCount, questAccessApplied, questAccessGated)
			if questAccessFailures > 0 then
				BotLog.error("[BotManager] initializeBotQuestAccess FAILED on {} bot(s) (first 3 errors logged above)", questAccessFailures)
			end
			-- Report what actually loaded, not what was planned.
			BotLog.info("[BotManager] All {} of {} bots loaded as INACTIVE ({} failed) in {}s.",
				loadedCount, planned, failedCount, string.format("%.1f", (Game.monotonicMs() - loadStartedAt) / 1000))
			-- From here on a slow tick or query is a warning (BotLog.slow).
			BotLog.setBotsLoaded(true)
			BotLog.debug("[BotManager] Use '/cavebot <name> active' to activate a bot at your position.")

			-- Check for persisted state restore (500ms after last bot is registered)
			addEvent(function()
				local cfgResult = db.storeQuery(
					"SELECT `config_value` FROM `bot_startup_config` WHERE `config_key` = 'should_restore_states'" .. BotWorldSql()
				)
				if cfgResult then
					local val = Result.getString(cfgResult, "config_value")
					Result.free(cfgResult)
					if val == "1" then
						BotLog.info("[BotManager] Restore flag set — restoring persisted bot states...")
						Game.botRestoreStates()
						-- Restored rows are consumed; tasks for unloaded bots remain persisted.
						-- Clear the flag so a crash before next graceful shutdown doesn't re-restore stale data.
						db.botAsyncQuery("UPDATE `bot_startup_config` SET `config_value`='0' WHERE `config_key`='should_restore_states'" .. BotWorldSql())
						BotLog.info("[BotManager] Bot state restore complete. Restore flag cleared.")
					else
						BotLog.info("[BotManager] No restore flag — bots activating fresh.")
					end
				else
					BotLog.warn("[BotManager] bot_startup_config not found — bots activate fresh.")
				end
			end, 500)
		end, 2000)
	end

	-- Bookkeeping for one slot's final outcome (success, or failure after the last attempt).
	local function settleSlot(i, name, player)
		if player then
			loadedCount = loadedCount + 1
			local guid = player:getGuid()
			BotPlayers[guid] = player
			table.insert(loadedGuids, tostring(guid))

			-- Register death handler
			player:registerEvent("BotDeath")
			-- Before anything can hibernate it (#57). Protected: an error here (e.g. a renamed
			-- Storage constant) must not abort the slice -- and would repeat for every bot.
			local qaOk, qaErr = pcall(initializeBotQuestAccess, player)
			if not qaOk then
				questAccessFailures = questAccessFailures + 1
				if questAccessFailures <= 3 then
					BotLog.error("[BotManager] initializeBotQuestAccess failed for '{}': {}", name, tostring(qaErr))
				end
			end

			-- Log every 10th bot
			if i % 10 == 0 or i == planned then
				BotLog.debug("[BotManager] Loaded bot " .. i .. "/" .. planned .. ": " .. name)
			end
		else
			failedCount = failedCount + 1
			BotLog.warn("[BotManager] Failed to load bot: " .. name)
		end
		if i % STARTUP_BATCH_LOG == 0 or i == planned then
			BotLog.debug("[BOT_BATCH] completed {}/{}; loaded={} failed={} elapsed={}ms delay={}ms maxLate={}ms maxLoad={}ms",
				i, planned, loadedCount, failedCount, Game.monotonicMs() - loadStartedAt, nextDelayMs, maxLatenessMs, maxLoadMs)
			maxLatenessMs, maxLoadMs = 0, 0
		end
	end

	local function scheduleSlice(i, attempt, delay)
		if i > planned then return end
		local due = Game.monotonicMs() + delay
		addEvent(function()
			local started = Game.monotonicMs()
			-- The first event always fires late: onStartup runs inside the server's own startup
			-- task, which keeps the dispatcher busy until the world is up. That is not pressure.
			local lateMs = i > 1 and math.max(0, started - due) or 0
			if lateMs > maxLatenessMs then maxLatenessMs = lateMs end
			local slowestMs = 0
			while true do
				local name = botNames[i]
				local t0 = Game.monotonicMs()
				local ok, player = pcall(Game.loadBotPlayer, name)
				local costMs = Game.monotonicMs() - t0
				if costMs > slowestMs then slowestMs = costMs end
				if costMs > maxLoadMs then maxLoadMs = costMs end
				if not ok then
					BotLog.error("[BotManager] Error loading bot '{}': {}", name, tostring(player))
					player = nil
				end
				if not player and attempt < 3 then
					scheduleSlice(i, attempt + 1, 1000)
					return
				end
				settleSlot(i, name, player)
				if i == planned then
					finishLoading()
					return
				end
				i, attempt = i + 1, 1
				if Game.monotonicMs() - started >= STARTUP_SLICE_MS then break end
			end
			-- Loads up to the 100 ms floor are healthy; only the excess counts as pressure.
			local pressureMs = math.max(lateMs, slowestMs - STARTUP_MIN_DELAY_MS)
			nextDelayMs = math.max(STARTUP_MIN_DELAY_MS, math.floor(nextDelayMs / 2),
				math.min(STARTUP_MAX_DELAY_MS, pressureMs * STARTUP_PRESSURE_MULT))
			scheduleSlice(i, 1, nextDelayMs)
		end, delay)
	end
	scheduleSlice(1, 1, STARTUP_MIN_DELAY_MS)

	return true
end

botStartup:register()

-- The rows follow the bots that log in and out: time of day, a bed, `/cavebot <name> inactive`. A bot that
-- sleeps is still online. Nothing is written while nobody logs in or out.
local botOnlineRows = GlobalEvent("BotOnlineRows")

function botOnlineRows.onThink(interval)
	if botsLoading then
		return true
	end
	local guids = Game.getOnlineBotGuids()
	if guids then
		table.sort(guids)
		if table.concat(guids, ",") ~= onlineRows then
			writeOnlineRows(guids)
		end
	end
	return true
end

botOnlineRows:interval(10000)
botOnlineRows:register()

-- Population manager: DISABLED — only polls bot_commands table for admin control
-- Max bytes of a command result persisted to bot_commands.result.
-- The column is TEXT (65535 BYTES), and db.escapeString can at worst double the length, so
-- 32000 is the largest provably safe cap. The previous value was 4096, which silently truncated
-- longer replies with no error -- the perf harness reads structured output back through this
-- channel, and a half-JSON reply parses as garbage rather than failing loudly.
local BOT_CMD_RESULT_MAX = 32000

local botManager = GlobalEvent("BotManager")

-- #233: exactly-once command execution. The poll is async on the single FIFO bot-DB worker, and
-- the row used to be marked processed only by the result UPDATE queued AFTER the command ran. Right
-- after a restart that worker is backlogged with bot loading, so the 1 s polls queued SELECT after
-- SELECT behind it; each returned the same `processed = 0` row before any UPDATE ran, and row 13295
-- (`dumpnav world`) executed 9 times in 4 s. Now:
--   * one poll in flight at a time (a SELECT is only queued once the previous callback ran; a lost
--     callback frees the slot after BOT_CMD_POLL_STALE_MS);
--   * the row is CLAIMED (processed = 1) before the command runs -- queued ahead of the next SELECT
--     on the same FIFO worker, so that SELECT cannot return it;
--   * ids this process already dispatched are never run again ([BOTCMD_DUP] if one comes back).
local BOT_CMD_POLL_STALE_MS = 30000
local botCmdPollSince = nil
local botCmdSeen = {}

local function runQueuedBotCommand(cmdId, botName, cmd)
	if botCmdSeen[cmdId] then
		BotLog.warn("[BOTCMD_DUP] id={} cmd='{}' bot='{}' returned again -- not re-run", cmdId, cmd, botName)
		return
	end
	botCmdSeen[cmdId] = true
	-- Claim before running: see the note above botCmdPollSince.
	db.botAsyncQuery(string.format(
		"UPDATE `bot_commands` SET `processed` = 1 WHERE `id` = %d AND `processed` = 0", cmdId))

	local resultText
	-- Global reload: parse `reload [debug,N | debug off]`
	-- _global / reload              → plain hot-reload, preserve current active set
	-- _global / reload debug,1      → hot-reload + activate 1 bot with debug stream
	-- _global / reload debug off    → hot-reload + activate all bots, clear debug
	local low = cmd:lower()
	if botName == "_global" and (low == "reload" or low:match("^reload%s")) then
		local opts = { source = "queue" }
		-- Parse from `cmd` (original case), NOT `low` — bot names must survive.
		local dbgSpec, dbgNames = BotSystem.parseDebugSpec(cmd)
		if dbgSpec then
			opts.debugCount = dbgSpec
			opts.debugBotNames = dbgNames
		end
		local rv = BotSystem.executeReload(opts)
		resultText = (rv and rv.message) or "reload returned nil"
	elseif botName == "_global" and low:match("^votes%f[%s%z]") then
		-- _global / votes status | votes roll <poll> <minutes> | ... : the /botvotes command
		resultText = table.concat(BotVotes.command(low:sub(6)), "\n")
	elseif low == "storages" then
		resultText = BotStorages.dump(botName)
	else
		-- 3rd arg labels the BOT_TEST_HARNESS `cmd` audit record only.
		resultText = Game.botCommand(botName, cmd, "queue") or ""
		-- Reply text is data, not a format string: JSON replies carry braces.
		BotLog.info("[BotManager] Command '{}' for '{}': {}", cmd, botName, resultText)
	end

	-- Persist result + timestamp
	db.botAsyncQuery(string.format(
		"UPDATE `bot_commands` SET `processed` = 1, `result` = %s, `executed_at` = %d WHERE `id` = %d",
		db.escapeString(resultText:sub(1, BOT_CMD_RESULT_MAX)), os.time(), cmdId))
end

function botManager.onThink(interval)
	-- Global command queue poll (so MySQL-based commands still work).
	-- JITTER FIX 2026-06-10: async — the sync db.storeQuery blocked the dispatcher
	-- for the full round-trip incl. databaseLock convoy behind worker-thread DB
	-- bursts (measured 376ms and 643ms tonight via DB_SYNC_SLOW). Command
	-- processing becomes eventually-consistent within the same 10s window.
	local nowMs = systemTime()
	if botCmdPollSince and nowMs - botCmdPollSince < BOT_CMD_POLL_STALE_MS then
		return true
	end
	botCmdPollSince = nowMs
	db.botAsyncStoreQuery(
		"SELECT `id`, `bot_name`, `command` FROM `bot_commands` WHERE `processed` = 0" .. BotWorldSql() .. " ORDER BY `id` ASC LIMIT 10",
		function(cmdResult)
			botCmdPollSince = nil
			if cmdResult then
				repeat
					runQueuedBotCommand(Result.getNumber(cmdResult, "id"), Result.getString(cmdResult, "bot_name"),
						Result.getString(cmdResult, "command"))
				until not Result.next(cmdResult)
				Result.free(cmdResult)
			end
		end)

	return true
end

botManager:interval(BOT_CONFIG.MANAGER_INTERVAL)
botManager:register()

-- Shutdown handler: save all active bot states to DB before server stops.
-- Sets should_restore_states=1 so next boot restores where bots left off.
local botShutdown = GlobalEvent("BotShutdown")

function botShutdown.onShutdown()
	BotLog.setBotsLoaded(false) -- the last save takes a second: no slow warnings about it
	BotLog.info("[BotManager] Server shutting down — saving bot states...")
	Game.botSaveStates()
	db.query(
		"INSERT INTO `bot_startup_config` (`config_key`, `config_value`" .. BotWorldCol() .. ") "
		.. "VALUES ('should_restore_states', '1'" .. BotWorldVal() .. ") "
		.. "ON DUPLICATE KEY UPDATE `config_value` = '1'"
	)
	BotLog.info("[BotManager] Bot states saved. Restore flag set for next boot.")

	-- Nobody is online on a server that is down.
	db.query(string.format(
		"DELETE FROM `players_online` WHERE `player_id` IN (SELECT `id` FROM `players` WHERE `account_id` IN (%s)%s)",
		BotResidents.botAccountsSql(), BotWorldSql()))
	return true
end

botShutdown:register()
