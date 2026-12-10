-- ============================================================================
-- Bot Hibernation -- spatial despawn with AI-state preservation
-- ============================================================================
-- Proximity monitor: every TICK_INTERVAL_MS, check each bot's distance to the
-- nearest real player. Bots far from any real player for HYSTERESIS_MS get
-- hibernated (Player object destroyed, BotState preserved). Bots that come
-- within DISTANCE_TILES of a real player wake immediately.
--
-- Hibernation reclaims both the bot's AI tick cost AND the world-reaction cost
-- (monster aggro toward the in-world Player). See CPU_BENCHMARK_2026-05-06.md.
-- ============================================================================

local HIBERNATION_CONFIG = {
    DISTANCE_TILES   = 100,    -- max |dx|,|dy| from a real player to stay awake (any z)
    HYSTERESIS_MS    = 30000,  -- ms with no real player nearby before hibernating
    TICK_INTERVAL_MS = 300,    -- proximity loop cadence (3 game ticks; was 1000)

    -- Rate limits prevent the game thread from blocking during traversal bursts.
    -- Each wake op does a synchronous DB load (~5-20ms); each hibernate op does
    -- a synchronous DB save via onRemoveCreature.
    MAX_HIBERNATES_PER_TICK = 5,
    MAX_WAKES_PER_TICK      = 5,

    -- Master switch: set false to disable the entire system without removing the file.
    ENABLED = true,

    -- PERF_INVESTIGATION_2026-05-24 pre-flight telemetry: emit a [BOT:TRANSITION]
    -- line on every wake / hibernate, with reason + hysteresis age. Logs ~one
    -- line per real wake / hibernate, so cost is bounded by transition rate,
    -- NOT by tick rate. Safe at low transition volume.
    -- Enabled 2026-06-09 for liveness diagnostics — pairs with the C++ [PROXIMITY]
    -- and [POPULATION] periodic logs to triangulate why few bots appear near players.
    TRANSITION_LOG_ENABLED = true,
}

local Hibernation = GlobalEvent("BotHibernationMonitor")

-- Per-guid timer: ms timestamp when the bot first became eligible to hibernate
-- (no real player within DISTANCE_TILES). Reset to 0 when a player approaches.
local noPlayerSince = {}

-- Squared Chebyshev distance check -- returns true if any real player is within
-- DISTANCE_TILES of (bx, by). Z is ignored entirely (any floor).
local function anyRealPlayerNear(bx, by, realPlayerPositions)
    local dist = HIBERNATION_CONFIG.DISTANCE_TILES
    for i = 1, #realPlayerPositions do
        local pos = realPlayerPositions[i]
        local dx = pos.x - bx
        local dy = pos.y - by
        if dx < 0 then dx = -dx end
        if dy < 0 then dy = -dy end
        if dx <= dist and dy <= dist then
            return true
        end
    end
    return false
end

-- #260: z-aware WAKE rule (keep-awake above stays z-blind, so nothing awake vanishes). A surface anchor
-- (z <= 7) wakes only surface bots; an underground anchor wakes bots within +-2 floors -- the engine's
-- botVisibleFrom floor rule, so every bot an anchor can see still passes. The engine owns the A/B switch
-- (`/cavebot wakez on|off`); it is read here every WAKEZ_POLL_MS. The teleport burst applies the same rule
-- engine-side (wakeBotsInRadius, [WAKEZ] burst ...).
local WAKEZ_POLL_MS = 10000
local WAKEZ_SURFACE = 7
local WAKEZ_LAYERS = 2
local wakeZOn = true
-- #109 scale test: `/cavebot keepawake on` holds every bot awake engine-side. Read with wakez (every
-- WAKEZ_POLL_MS); while on, no bot is asked to hibernate at all (each refused ask used to cost a
-- Game.botHibernate call plus the pin/assist re-reads, ~1600 asks/s at 500 awake bots).
local keepAwakeOn = false
local wakeZPolledAt = -WAKEZ_POLL_MS
local zHeld = {}       -- guid -> true: hibernated bots in the x/y ring that the floor rule kept asleep
local zHeldCount = 0   -- distinct entries in zHeld since the last 60-tick line

local function wakeZReachable(az, bz)
    if az <= WAKEZ_SURFACE then
        return bz <= WAKEZ_SURFACE
    end
    local dz = az - bz
    if dz < 0 then dz = -dz end
    return dz <= WAKEZ_LAYERS
end

-- anyRealPlayerNear plus the floor rule: true if an anchor within DISTANCE_TILES may wake a bot on bz.
local function anyAnchorWakes(bx, by, bz, realPlayerPositions)
    local dist = HIBERNATION_CONFIG.DISTANCE_TILES
    for i = 1, #realPlayerPositions do
        local pos = realPlayerPositions[i]
        local dx = pos.x - bx
        local dy = pos.y - by
        if dx < 0 then dx = -dx end
        if dy < 0 then dy = -dy end
        if dx <= dist and dy <= dist and wakeZReachable(pos.z, bz) then
            return true
        end
    end
    return false
end

local diagTickCount = 0
-- #307: bots the no-anchor branch found awake but missing from BotPlayers (an engine wake), cumulative.
-- Printed on the 60-tick [BotHibernation] line; each one also logs [BOT:TRANSITION] dir=adopt.
local noAnchorAdopted = 0

-- #334: bots pinned by `/cavebot <bot> pin on` (an engine-side pin, not BotDebugPinned). The engine refuses
-- to hibernate them, so asking every tick only produced `[PIN] hibernate skipped ... path=lua` once a minute
-- per pinned bot. The pin is read with `pin status` once its hysteresis expires and re-read every
-- PIN_RECHECK_MS (a `pin off` is seen within that); a pinned bot is then not asked at all.
-- #448: a bot pinned AFTER its last read was asked (and refused) every tick until the re-read, ~300
-- `[PIN] ... refusals=` a minute. A refused ask now re-reads the pin at once (`force`, at most once per bot
-- per ASSIST_POLL_MS, the #440 refusal backoff below), so a fresh pin costs one refusal. Journal: the
-- `pin ... learned=refusal` line, and `pinLearned=` on the 60-tick line.
local PIN_RECHECK_MS = 120000
local pinCache = {}   -- guid -> { pinned = bool, at = ms }
local pinLearned = 0  -- pins learned from a refusal since the last 60-tick line
local function botIsPinned(b, now, force)
    local c = pinCache[b.guid]
    if force or c == nil or now - c.at >= PIN_RECHECK_MS then
        local r = Game.botCommand(b.name, "pin status", "hibernation") or ""
        local pinned = string.find(r, "pinned=yes", 1, true) ~= nil
        if c == nil or c.pinned ~= pinned then
            if force and pinned then
                pinLearned = pinLearned + 1
            end
            logger.info(string.format("[BotHibernation] pin guid=%d name=%s pinned=%s learned=%s -> %s", b.guid,
                tostring(b.name), tostring(pinned), force and "refusal" or "recheck",
                pinned and "not asked to hibernate" or "normal"))
        end
        c = { pinned = pinned, at = now }
        pinCache[b.guid] = c
    end
    return c.pinned
end

-- #440: a guild-assist ally is held by the engine on this path (`[GUILD_ASSIST] hibernate held ... path=lua`)
-- until the assist releases it, and asking every 300 ms made holds=~100 per 30 s per ally. After a refused ask
-- the engine's ally list (`guilds assist held`, read at most once per tick and once per bot per
-- ASSIST_POLL_MS) is checked; a listed ally is not asked again for the engine's retryMs.
-- Journal: `[BotHibernation] assist backoff start|end guid= name=`, `assistBackoff= assistSkips=` on the 60-tick line.
local ASSIST_POLL_MS = 10000
local assistBackoffUntil = {} -- guid -> ms: a held ally is not asked to hibernate before this
local assistBackoffName = {}  -- guid -> name: for the end line of an ally that has left the bot list (#448)
local assistPolledAt = {}     -- guid -> ms: the last `held` read a refusal of this bot triggered
local assistSkipsByGuid = {}  -- guid -> asks skipped in the current backoff episode
local assistSkips = 0         -- asks skipped since the last 60-tick line

-- Parses `assistheld n=<k> retryMs=<ms> guids=<g,g,...>`. Returns (set of held guids, retryMs), or nil.
local function assistHeldRead()
    local r = Game.botCommand("_global", "guilds assist held", "hibernation") or ""
    local retry = tonumber(string.match(r, "retryMs=(%d+)"))
    if not retry then
        return nil
    end
    local held = {}
    for g in string.gmatch(string.match(r, "guids=([%d,]*)") or "", "%d+") do
        held[tonumber(g)] = true
    end
    return held, retry
end

local function assistBackoffEnd(b, why)
    if assistBackoffUntil[b.guid] == nil then
        return
    end
    logger.info(string.format("[BotHibernation] assist backoff end guid=%d name=%s reason=%s skipped=%d", b.guid,
        tostring(b.name or assistBackoffName[b.guid]), why, assistSkipsByGuid[b.guid] or 0))
    assistBackoffUntil[b.guid] = nil
    assistBackoffName[b.guid] = nil
    assistSkipsByGuid[b.guid] = nil
end

-- #516: generic refusal backoff. A refused Game.botHibernate (any reason: in-view guard, trade, NPC talk,
-- cast viewer, pin, assist hold, a scale-test keepawake, a future guard or a bug) used to be re-asked every
-- 300 ms tick with no limit -- ~1,600 asks/s at 500 awake bots under keepawake (#109). Now, per bot:
--   * the first REFUSE_FREE_MS of a refusal streak still asks every tick (the NPC-talk defer, #386/#429,
--     counts on asks closer than its 1.5 s streak gap and lets the bot go after <= 6 s);
--   * after that the bot is asked again only after a delay that doubles per refusal, from REFUSE_BASE_MS up
--     to REFUSE_CAP_MS;
--   * the streak ends (next ask is immediate) when the bot hibernates, a real player comes near (its
--     hysteresis restarts), it is seen hibernated, or it leaves the bot list.
-- Refused asks also count toward MAX_ASKS_PER_TICK, so a mass refusal is bounded even inside the free window.
-- REFUSE_BACKOFF_ENABLED = false is the measure-only arm: the counters still run, nobody is backed off or capped.
-- Journal: `[HIB_REFUSE]` every REFUSE_LOG_MS: asks, refused, hibernated, skipped (backed-off asks not made),
-- capped, streaks (bots in a refusal streak), backoff (bots waiting now), top refused bots. Closed-loop
-- threshold: refused < REFUSE_WARN_PER_MIN per minute in normal play; above it the line is a WARN.
local REFUSE_BACKOFF_ENABLED = true
local REFUSE_FREE_MS = 7000
local REFUSE_BASE_MS = 1000
local REFUSE_CAP_MS = 30000
local MAX_ASKS_PER_TICK = 25
local REFUSE_LOG_MS = 60000
local REFUSE_WARN_PER_MIN = 300
local refuseStreak = {} -- guid -> { since = ms, n = refusals, untilMs = ms, name = string }
local refuseStats = { asks = 0, refused = 0, hibernated = 0, skipped = 0, capped = 0 }
local refuseByGuid = {} -- guid -> { n = refusals in the current log window, name }
local refuseLogAt = nil

local function refuseStreakEnd(guid)
    refuseStreak[guid] = nil
end

local function refuseNote(b, monoNow)
    refuseStats.refused = refuseStats.refused + 1
    local r = refuseByGuid[b.guid]
    if r == nil then
        r = { n = 0, name = b.name }
        refuseByGuid[b.guid] = r
    end
    r.n = r.n + 1
    local s = refuseStreak[b.guid]
    if s == nil then
        s = { since = monoNow, n = 0, untilMs = 0, name = b.name }
        refuseStreak[b.guid] = s
    end
    s.n = s.n + 1
    if REFUSE_BACKOFF_ENABLED and monoNow - s.since >= REFUSE_FREE_MS then
        s.k = (s.k or 0) + 1
        local delay = REFUSE_BASE_MS * (2 ^ (s.k - 1))
        if delay > REFUSE_CAP_MS then delay = REFUSE_CAP_MS end
        s.untilMs = monoNow + delay
    end
end

local function refuseLog(monoNow)
    if refuseLogAt == nil then
        refuseLogAt = monoNow
        return
    end
    if monoNow - refuseLogAt < REFUSE_LOG_MS then
        return
    end
    local windowMs = monoNow - refuseLogAt
    refuseLogAt = monoNow
    local streaks, waiting = 0, 0
    for _, s in pairs(refuseStreak) do
        streaks = streaks + 1
        if s.untilMs > monoNow then waiting = waiting + 1 end
    end
    local top = {}
    for _, r in pairs(refuseByGuid) do top[#top + 1] = r end
    table.sort(top, function(a, b) return a.n > b.n end)
    local parts = {}
    for i = 1, math.min(3, #top) do
        parts[#parts + 1] = string.format("%s:%d", tostring(top[i].name), top[i].n)
    end
    local perMin = math.floor(refuseStats.refused * 60000 / math.max(windowMs, 1) + 0.5)
    local line = string.format(
        "[HIB_REFUSE] window=%ds backoff=%s asks=%d refused=%d hibernated=%d skipped=%d capped=%d streaks=%d waiting=%d refusedPerMin=%d threshold=%d top=%s",
        math.floor(windowMs / 1000 + 0.5), REFUSE_BACKOFF_ENABLED and "on" or "off", refuseStats.asks,
        refuseStats.refused, refuseStats.hibernated, refuseStats.skipped, refuseStats.capped, streaks, waiting,
        perMin, REFUSE_WARN_PER_MIN, #parts > 0 and table.concat(parts, ",") or "-")
    if perMin > REFUSE_WARN_PER_MIN then
        logger.warn(line .. " ALERT=refusals_over_threshold")
    else
        logger.info(line)
    end
    refuseStats = { asks = 0, refused = 0, hibernated = 0, skipped = 0, capped = 0 }
    refuseByGuid = {}
end

function Hibernation.onThink(interval)
    if not HIBERNATION_CONFIG.ENABLED then return true end
    if BOT_CONFIG and BOT_CONFIG.MASTER_DISABLE then return true end

    diagTickCount = diagTickCount + 1
    if diagTickCount == 1 or (diagTickCount % 60) == 0 then
        logger.info(string.format("[BotHibernation] tick #%d firing", diagTickCount))
    end

    -- JITTER DIAGNOSTIC (JITTER_ROOT_CAUSE_DIAGNOSTIC.md §3.7):
    -- wall-clock timing of the proximity-loop body. Uses Game.monotonicMs (OTSYS_TIME)
    -- to catch mutex blocks inside getBotHibernationStates that os.clock() would miss.
    local jitter_bodyStart = Game.monotonicMs and Game.monotonicMs() or 0

    -- Build proximity-anchor position list once per tick. Anchors are:
    --   1. Real (non-bot) players.
    --   2. Bot players currently being watched via cast (viewer count > 0).
    -- A cast-watched bot acts as a proximity anchor so neighboring bots stay
    -- awake while the viewer watches, mirroring the wake-radius behavior real
    -- players get via Game::internalTeleport → wakeBotsInRadius.
    -- The watched bot itself is already prevented from hibernating by the
    -- bot_engine.cpp cast-viewer guard, so this only affects its neighbors.
    -- 200 bots + 1-3 real players (+ a handful of cast-watched bots): ~5 µs.
    local realPlayerPositions = {}
    -- #307: every awake bot body, collected in the same pass. The no-anchor branch below used to walk
    -- only the Lua BotPlayers cache, and a bot woken by the ENGINE (party co-wake, explicit wake, a
    -- schedule) is not in it until an anchor tick syncs it -- with no anchor anywhere that never
    -- happens, so the bot never reached the hysteresis and stayed awake for good.
    local awakeBots = {}
    for _, p in ipairs(Game.getPlayers()) do
        if (not p:isBotPlayer()) or (p:getCastViewerCount() > 0) then
            realPlayerPositions[#realPlayerPositions + 1] = p:getPosition()
        end
        if p:isBotPlayer() then
            awakeBots[#awakeBots + 1] = p
        end
    end

    -- TIER 2-G (PERF_INVESTIGATION_2026-05-24): when no anchors exist (no real
    -- players online + no cast viewers), no hibernated bot can possibly wake.
    -- The 500-entry C++ snapshot via Game.getBotHibernationStates() costs
    -- significant shared_ptr<Tile> alloc per bot (perf samples up to 42.99% of
    -- post-stall CPU on __shared_ptr<Tile>::__shared_ptr). Skip the full snapshot
    -- and build a minimal awake-only iteration set from the Lua BotPlayers cache
    -- (typically 0-30 entries vs the full 500). This:
    --   • Still progresses awake bots through hibernation hysteresis (so they
    --     get hibernated within HYSTERESIS_MS of the last anchor disappearing)
    --   • Skips per-tile lookups for hibernated bots (no work needed for them
    --     when no anchor can come close)
    --   • Auto-resyncs on the next tick that has anchors (full snapshot runs)
    local nAnchors = #realPlayerPositions
    local botStates
    local jitter_getStatesMs = 0

    if nAnchors == 0 then
        botStates = {}
        -- #307: the awake set is the bot bodies in the world (not the BotPlayers cache, which misses
        -- engine wakes). A body not yet in the cache is adopted here; the sync below then caches it.
        for i = 1, #awakeBots do
            local p = awakeBots[i]
            if not p:isRemoved() then
                local guid = p:getGuid()
                local pos = p:getPosition()
                if BotPlayers ~= nil and BotPlayers[guid] == nil then
                    noAnchorAdopted = noAnchorAdopted + 1
                    logger.info(string.format(
                        "[BOT:TRANSITION] dir=adopt guid=%d name=%s at=(%d,%d,%d) reason=no_anchor_engine_wake",
                        guid, p:getName(), pos.x, pos.y, pos.z))
                end
                botStates[#botStates + 1] = {
                    guid = guid, name = p:getName(),
                    hibernated = false, active = true,
                    x = pos.x, y = pos.y, z = pos.z,
                }
            end
        end
    else
        -- JITTER DIAGNOSTIC: time the C++→Lua state snapshot separately
        local jitter_getStatesStart = Game.monotonicMs and Game.monotonicMs() or 0
        -- Snapshot bot state into Lua table once. C++ side iterates bots_ vector + g_game().getPlayers().
        botStates = Game.getBotHibernationStates()
        jitter_getStatesMs = (Game.monotonicMs and Game.monotonicMs() or 0) - jitter_getStatesStart
        if not botStates then
            if diagTickCount % 30 == 0 then logger.info("[BotHibernation] getBotHibernationStates returned nil") end
            return true
        end
    end
    -- Periodic visibility into proximity-loop state (every 60s)
    if (diagTickCount % 60) == 0 then
        local hibCount, awakeCount = 0, 0
        for i = 1, #botStates do
            if botStates[i].hibernated then hibCount = hibCount + 1
            elseif botStates[i].active then awakeCount = awakeCount + 1
            end
        end
        local backoffCount = 0
        for _ in pairs(assistBackoffUntil) do backoffCount = backoffCount + 1 end
        logger.info(string.format("[BotHibernation] %d bots: hibernated=%d awake=%d, %d real players, adopted=%d wakez=%s zheld=%d assistBackoff=%d assistSkips=%d pinLearned=%d",
            #botStates, hibCount, awakeCount, #realPlayerPositions, noAnchorAdopted, wakeZOn and "on" or "off", zHeldCount,
            backoffCount, assistSkips, pinLearned))
        zHeld = {}
        zHeldCount = 0
        assistSkips = 0
        pinLearned = 0
    end

    -- #260: read the engine's switch (cheap; a missing/old engine keeps the last value, default on).
    local monoNow = Game.monotonicMs and Game.monotonicMs() or (os.time() * 1000)
    if monoNow - wakeZPolledAt >= WAKEZ_POLL_MS then
        wakeZPolledAt = monoNow
        local r = Game.botCommand("_global", "wakez status", "hibernation") or ""
        if string.find(r, "wakez=off", 1, true) then
            wakeZOn = false
        elseif string.find(r, "wakez=on", 1, true) then
            wakeZOn = true
        end
        local ka = Game.botCommand("_global", "keepawake status", "hibernation") or ""
        local kaOn = string.find(ka, "[KEEPAWAKE] on", 1, true) ~= nil
        if kaOn ~= keepAwakeOn then
            keepAwakeOn = kaOn
            logger.info(string.format("[BotHibernation] keepawake=%s -> %s", kaOn and "on" or "off",
                kaOn and "no hibernate asks" or "normal hysteresis"))
        end
    end
    refuseLog(monoNow) -- #516: the [HIB_REFUSE] line, once per REFUSE_LOG_MS

    local now = os.time() * 1000  -- ms; matches OTSYS_TIME() granularity loosely
    local hibernatesFired = 0
    local asksFired = 0 -- #516: every Game.botHibernate call this tick, refused or not
    local wakesFired = 0
    local seenGuids = {}
    local tickHeld, tickRetryMs = nil, 0 -- #440: `guilds assist held`, read lazily (false = read failed)

    -- PERF_INVESTIGATION_2026-05-24 Phase B (2026-06-01): LRU sort by lastWakeAttemptMs
    -- ascending (oldest first). When the density cap blocks some wakes, the skipped
    -- bots have their lastWakeAttemptMs updated by shouldGateWake on the C++ side, so
    -- they rotate to the back of the queue next iteration — no permanent dead zones
    -- at high-density chokepoints (temple, boat). Cost: ~100µs for 500 entries.
    table.sort(botStates, function(a, b)
        return (a.lastWakeAttemptMs or 0) < (b.lastWakeAttemptMs or 0)
    end)

    for i = 1, #botStates do
        local b = botStates[i]
        seenGuids[b.guid] = true

        -- Debug-pinned bots are exempt from hibernation entirely. A bot under observation
        -- must stay awake for as long as the operator needs; previously it hibernated after
        -- HYSTERESIS_MS (30s) with no player nearby, which is shorter than a cross-floor walk
        -- takes and made long-route debugging impossible. Wake it if it somehow hibernated
        -- (e.g. pinned while already asleep), then skip all hibernate/wake bookkeeping.
        if BotDebugPinned ~= nil and BotDebugPinned[b.guid] then
            if b.hibernated then
                Game.botWake(b.guid)
            end
            -- Maintain BotActive/BotPlayers for pinned bots too. Skipping this was a real bug:
            -- BotSystem.thinkEvent clears setCastBroadcasting when BotActive[guid] is false
            -- (bot_system.lua ~3009), so a pinned debug bot silently dropped out of the @cast
            -- list — exactly when an operator most wants to watch it. Only the hibernate/wake
            -- DECISION is skipped below, never this bookkeeping.
            if BotPlayers ~= nil then
                local p = BotPlayers[b.guid]
                if p == nil or p:isRemoved() then
                    p = Player(b.name)
                    if p then BotPlayers[b.guid] = p end
                end
                -- Re-arm broadcasting if the watchdog already turned it off.
                if p and not p:isRemoved() and not p:isCastBroadcasting() then
                    p:setCastBroadcasting(true)
                end
            end
            if BotActive ~= nil then BotActive[b.guid] = true end
            noPlayerSince[b.guid] = nil
            goto continue_bot
        end

        -- Defensive sync: keep BotPlayers + BotActive in sync with whether the bot
        -- has a live Player object. Critical for cast list correctness:
        -- BotSystem.thinkEvent (bot_system.lua:2563-2568) periodically checks
        -- BotActive[guid] and CLEARS setCastBroadcasting(false) if not active.
        -- The C++ wakeBot sets broadcasting=true but doesn't touch BotActive, so
        -- without this sync the Lua watchdog re-clears broadcasting ~500ms later
        -- and the woken bot drops out of the cast list.
        if BotPlayers ~= nil then
            if b.hibernated then
                if BotPlayers[b.guid] ~= nil then BotPlayers[b.guid] = nil end
                if BotActive ~= nil then BotActive[b.guid] = false end
            else
                if BotPlayers[b.guid] == nil then
                    local p = Player(b.name)
                    if p then BotPlayers[b.guid] = p end
                end
                -- Bot is awake (active in C++) — Lua side must mirror so the
                -- thinkEvent watchdog doesn't clear setCastBroadcasting.
                if BotActive ~= nil and BotActive[b.guid] ~= true then
                    BotActive[b.guid] = true
                end
            end
        end

        local nearPlayer = anyRealPlayerNear(b.x, b.y, realPlayerPositions)

        if b.hibernated then
            -- #448: an ally the assist logout path hibernated (not this loop) ends its backoff by name here.
            assistBackoffEnd(b, "hibernated")
            refuseStreakEnd(b.guid) -- #516
            -- #260: the floor rule. zHeld counts the bots it holds (in both arms of the A/B switch).
            local wakeNear = nearPlayer
            if nearPlayer and not anyAnchorWakes(b.x, b.y, b.z or 7, realPlayerPositions) then
                if not zHeld[b.guid] then
                    zHeld[b.guid] = true
                    zHeldCount = zHeldCount + 1
                end
                if wakeZOn then wakeNear = false end
            end
            -- Wake immediately on any real-player approach. Cascades to teammates
            -- via C++ wakeBot (party hunt leader cascade).
            if wakeNear and wakesFired < HIBERNATION_CONFIG.MAX_WAKES_PER_TICK then
                if Game.botWake(b.guid) then
                    wakesFired = wakesFired + 1
                    noPlayerSince[b.guid] = nil
                    -- Refresh the Lua BotPlayers reference to the newly materialized Player.
                    -- The old shared_ptr (if any) was to the destroyed Player.
                    if BotPlayers ~= nil then
                        local newPlayer = Player(b.name)
                        if newPlayer then BotPlayers[b.guid] = newPlayer end
                    end
                    if HIBERNATION_CONFIG.TRANSITION_LOG_ENABLED then
                        logger.info(string.format(
                            "[BOT:TRANSITION] dir=wake guid=%d name=%s at=(%d,%d,%d) reason=proximity",
                            b.guid, tostring(b.name), b.x or 0, b.y or 0, b.z or 0))
                    end
                end
            end
        elseif b.active then
            -- Awake bot: check if it qualifies for hibernation
            if nearPlayer or keepAwakeOn then
                noPlayerSince[b.guid] = nil  -- reset timer (#109: keepawake on = never asked)
                refuseStreakEnd(b.guid)      -- #516: a new hysteresis starts a new refusal streak
            else
                if not noPlayerSince[b.guid] then
                    -- JITTER FIX: subtract random 0-10s from start time to stagger hibernation
                    -- across a 10s window instead of all bots hitting HYSTERESIS_MS together.
                    -- When user walks away from 20+ bots, they all START their hysteresis at
                    -- nearly the same moment. Without jitter, all 20 hibernate at exactly the
                    -- 30s mark, causing ~20 sync DB writes + removeCreature calls in one tick.
                    -- With 0-10s subtraction, each bot is "10s into hysteresis" already, so
                    -- effective hysteresis is 20-30s spread evenly over 10s = ~2 bots/sec.
                    noPlayerSince[b.guid] = now - math.random(0, 10000)
                elseif (now - noPlayerSince[b.guid]) >= HIBERNATION_CONFIG.HYSTERESIS_MS then
                    -- #276: a bot pinned by `/cavebot <bot> pin on` is NOT in BotDebugPinned (that
                    -- table is only filled by `reload debug,...`), so it reaches this call. The
                    -- engine's hibernateBot refuses every pinned bot on this path (journal:
                    -- `[PIN] hibernate skipped ... path=lua`, once a minute per bot with a refusal
                    -- count) and returns false, so nothing below runs and the bot stays awake.
                    -- #334: botIsPinned (above) now keeps a pinned bot from being asked at all.
                    local backoffUntil = assistBackoffUntil[b.guid]
                    local refuse = refuseStreak[b.guid]
                    if refuse ~= nil and monoNow < refuse.untilMs then
                        -- #516: refused before; not asked again until its backoff is over.
                        refuseStats.skipped = refuseStats.skipped + 1
                    elseif REFUSE_BACKOFF_ENABLED and asksFired >= MAX_ASKS_PER_TICK then
                        -- #516: refused asks count too; the rest are asked on a later tick.
                        refuseStats.capped = refuseStats.capped + 1
                    elseif backoffUntil ~= nil and now < backoffUntil then
                        -- #440: a held guild-assist ally; asked again once the engine's retryMs is over.
                        assistSkips = assistSkips + 1
                        assistSkipsByGuid[b.guid] = (assistSkipsByGuid[b.guid] or 0) + 1
                    elseif hibernatesFired < HIBERNATION_CONFIG.MAX_HIBERNATES_PER_TICK and not botIsPinned(b, now) then
                        local hysteresisAge = now - noPlayerSince[b.guid]
                        asksFired = asksFired + 1
                        refuseStats.asks = refuseStats.asks + 1
                        if not Game.botHibernate(b.guid) then
                            refuseNote(b, monoNow) -- #516
                            -- #440: refused. Is it a guild-assist ally? (One engine read per tick at most,
                            -- once per bot per ASSIST_POLL_MS; other refusals -- trade, NPC talk -- are unchanged.)
                            -- #448: first, is it a bot pinned since its last pin read? Same per-bot poll gate.
                            if now - (assistPolledAt[b.guid] or -ASSIST_POLL_MS) >= ASSIST_POLL_MS then
                                assistPolledAt[b.guid] = now
                                if not botIsPinned(b, now, true) then -- a pinned one: not asked again before the next re-read
                                    if tickHeld == nil then
                                        tickHeld, tickRetryMs = assistHeldRead()
                                        if tickHeld == nil then tickHeld = false end
                                    end
                                    if tickHeld and tickHeld[b.guid] then
                                        if assistBackoffUntil[b.guid] == nil then
                                            assistSkipsByGuid[b.guid] = 0
                                            logger.info(string.format(
                                                "[BotHibernation] assist backoff start guid=%d name=%s retryMs=%d (guild-assist ally held; not asked again before then)",
                                                b.guid, tostring(b.name), tickRetryMs))
                                        end
                                        assistBackoffUntil[b.guid] = now + tickRetryMs
                                        assistBackoffName[b.guid] = b.name
                                    elseif tickHeld then
                                        assistBackoffEnd(b, "released")
                                    end
                                end
                            end
                        else
                            assistBackoffEnd(b, "hibernated")
                            refuseStreakEnd(b.guid) -- #516
                            refuseStats.hibernated = refuseStats.hibernated + 1
                            hibernatesFired = hibernatesFired + 1
                            noPlayerSince[b.guid] = nil
                            -- Drop the Lua-side strong ref so the destroyed Player can
                            -- actually be released from memory. Restored on wake above.
                            if BotPlayers ~= nil then
                                BotPlayers[b.guid] = nil
                            end
                            if HIBERNATION_CONFIG.TRANSITION_LOG_ENABLED then
                                logger.info(string.format(
                                    "[BOT:TRANSITION] dir=hibernate guid=%d name=%s at=(%d,%d,%d) reason=hysteresis_expired age_ms=%d",
                                    b.guid, tostring(b.name), b.x or 0, b.y or 0, b.z or 0, hysteresisAge))
                            end
                        end
                    end
                end
            end
        end

        ::continue_bot::
    end

    -- Garbage-collect timers for bots that no longer exist (e.g., unregistered)
    for guid, _ in pairs(noPlayerSince) do
        if not seenGuids[guid] then
            noPlayerSince[guid] = nil
        end
    end
    -- #440: a backoff not renewed for a minute (the ally left through its own logout, or a player came near)
    -- ends here; read timestamps older than the poll interval carry nothing.
    -- #448: an ally missing from the list whose body is gone was hibernated by the assist logout path (the
    -- no-anchor list holds awake bodies only), so that is the reason logged, with the name kept at the start.
    for guid, untilMs in pairs(assistBackoffUntil) do
        if not seenGuids[guid] or now - untilMs >= 60000 then
            local why = "expired"
            if not seenGuids[guid] then
                local name = assistBackoffName[guid]
                why = (name ~= nil and Player(name) == nil) and "hibernated" or "not_listed"
            end
            assistBackoffEnd({ guid = guid }, why)
        end
    end
    for guid, _ in pairs(refuseStreak) do -- #516: a bot gone from the list ends its streak
        if not seenGuids[guid] then
            refuseStreak[guid] = nil
        end
    end
    for guid, at in pairs(assistPolledAt) do
        if now - at >= ASSIST_POLL_MS then
            assistPolledAt[guid] = nil
        end
    end

    -- JITTER DIAGNOSTIC: log if loop body or getStates exceeded threshold
    if Game.monotonicMs then
        local jitter_bodyMs = Game.monotonicMs() - jitter_bodyStart
        if jitter_bodyMs > 20 or jitter_getStatesMs > 10 then
            logger.warn(string.format(
                "[HIB_LOOP_SLOW] body=%dms getStates=%dms iter=%d wakes=%d hibs=%d",
                jitter_bodyMs, jitter_getStatesMs, #botStates, wakesFired, hibernatesFired))
        end
    end

    return true
end

Hibernation:interval(HIBERNATION_CONFIG.TICK_INTERVAL_MS)
Hibernation:register()
