--[[
	The Lightbearer (Nov 11 -> Nov 15, rewards to Nov 30; `lightbearer`).

	The Lightbearer +, "Lightbringer's Basin", "Magical Torch", "Lucius",
	"Statue of Fafnar (Lightbearer)", "Blazebringer":
	  - Lucius (Yalahar, Magician Quarter) gives a Magical Torch ("mission", "yes"). Torches are not
	    bound to a player and vanish at the end of November.
	  - 10 Lightbringer's Basins (item 9043) burn for 180 minutes. Using a torch on one resets it to
	    180/180 ("<name> keeps the basin burning for another three hours."). Each character may light
	    each basin once per year (here: per occurrence, the window's `occ`). A lighting may bring 5
	    minutes of basin creatures (packs of 1-5, harder at the 3rd/4th wave, then easier), with the
	    basin's very rare bestiary creature among them; killing them is not required.
	  - All ten must burn for the whole event (96 h). One going out fails the world: Essences of
	    Darkness raid every city. Success: Spirits of Light (heal players) in every city, and the
	    rewards until Nov 30: +10 % shared party experience, +3 % life / +1 % mana leech, and the
	    reward room south-west of Kazordoon's main gate (Wagon Ticket): the Statue of Fafnar
	    (Silver / Golden Fafnar Trophy, Keeper of the Flame / True Lightbearer, I Did My Part) and the
	    reward chests (1+ basins: Midnight Shards + Brocade Backpack; all 10: extra Brocade Backpack,
	    Crown Backpack, once per character a Moon Backpack with the Deed of Ownership). Santa Claus
	    gives the Blazebringer mount to a character who lit all 10 on a successful world.

	Canary had only the items, the achievements, the bestiary creatures and an empty Lucius NPC
	(placed permanently in the reward room). Everything below is new; nothing of Canary's core is
	rewritten. Deviations, each forced by Canary's map:
	  - The Temple of Light island (Lucius' trip, the "bad side") is not on Canary's map (only
	    water at 124.227/125.45): Lucius hands out the torch in Yalahar.
	  - The basins are not on the map: they are created at their official positions while the
	    event runs (and vanish with the next restart).
	  - Downtime does not burn the basins: a server that was off (our servers restart at every
	    server save; a local server may be off for days) shifts every basin's timer by the gap.

	State
	  KV `lightbearer` (global, public: the C++ player bots read it), key `world` (a map):
	    occ          the occurrence this state belongs to (AnnualEvents.window("lightbearer").occ =
	                 the start of EventsScheduler's window)
	    result       0 running, 1 won, 2 failed
	    failedBasin  basin index that went out (0 = none), failedAt (unix)
	    lastSeen     heartbeat (unix), for the downtime shift
	    rewardUntil  end of the reward days (unix)
	    l1..l10      unix time each basin was last lit (burns until + 10800)
	    n1..n10      lightings of each basin this occurrence
	  Player KV `lightbearer`: `lit` = { occ, mask } (bit i-1 = basin i lit this occurrence),
	    `allTen` = occ of the last occurrence with all ten lit (Santa's Blazebringer),
	    `moonBackpack` = true once given (once per character). Reward claims: AnnualEvents.claim
	    (`claim-<what>` = occ).

	Telemetry: `[Annual Events] lightbearer: ...` per action, a 60 s summary line while running.
	GM: /event info|start|stop lightbearer; test actions `/event <action> lightbearer`: fail [basin] | reward | mine.
]]

local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "lightbearer"
local BASIN_ID = 9043
local TORCH_ID = 9042
local BURN = 180 * 60
local RESPAWN_CHANCE = 25 -- % of lightings that bring the 5 minutes of basin creatures
local UNIQUE_CHANCE = 6 -- % per spawned creature to be the basin's very rare bestiary creature
local RUNNING, WON, FAILED = 0, 1, 2

-- the official data minimap coordinates (centermark), checked against Canary's otservbr.otbm: every tile
-- has ground and no wall. Monsters: the official quest details creature list of each basin; `unique` =
-- the bestiary creature only found there.
local BASINS = {
	{ name = "Formorgar Glacier", pos = Position(32080, 31122, 1), unique = "Bane of Light", mobs = { "Polar Bear", "Winter Wolf", "Mammoth", "Ice Golem", "Wyvern", "Crystal Spider" } },
	{ name = "Plains of Havoc", pos = Position(32829, 32355, 7), unique = "Midnight Warrior", mobs = { "Skeleton", "Ghoul", "Minotaur Guard", "Minotaur Archer", "Cyclops", "Hunter", "Orc Berserker", "Orc Leader", "Wyvern", "Giant Spider" } },
	{ name = "Forbidden Lands", pos = Position(33016, 32554, 7), unique = "Midnight Spawn", mobs = { "Stone Golem", "Massive Earth Elemental", "Carniphila", "Behemoth" } },
	{ name = "Dwacatra", pos = Position(32599, 31899, 14), unique = "Bride of Night", mobs = { "Dwarf Soldier", "Dwarf Guard", "Orc Shaman", "Orc Berserker", "Minotaur", "Minotaur Archer", "Minotaur Mage" } },
	{ name = "Ramoa", pos = Position(31895, 32584, 7), unique = "Shadow Hound", mobs = { "Crypt Shambler", "Bonebeast", "Demon Skeleton", "Giant Spider", "Water Elemental" } },
	{ name = "Hero Cave", pos = Position(33231, 31638, 13), unique = "Herald of Gloom", mobs = { "Stalker", "Dark Magician", "Bonelord", "Demon Skeleton", "Monk", "Hunter", "Priestess", "Dragon", "Hero" } },
	{ name = "Drefia", pos = Position(33016, 32385, 11), unique = "Acolyte of Darkness", mobs = { "Skeleton", "Demon Skeleton", "Mummy", "Ghost", "Necromancer", "Shadow Pupil", "Ghoul", "Blood Hand", "Blood Priest", "Gravedigger" } },
	{ name = "Hellgate", pos = Position(32751, 31643, 14), unique = "Nightslayer", mobs = { "Bonelord", "Elder Bonelord", "Demon Skeleton", "Rotworm", "Skeleton", "Slime" } },
	{ name = "Tarpit Tomb", pos = Position(33193, 32691, 11), unique = "Doomsday Cultist", mobs = { "Ghoul", "Skeleton", "Carniphila", "Honour Guard" } },
	{ name = "Magician Quarter", pos = Position(32824, 31032, 8), unique = "Duskbringer", mobs = { "Plaguesmith", "Hellspawn", "Necromancer", "Gozzler" } },
}
-- difficulty of the five respawn waves (one a minute): pack size range and the share of the
-- basin's list (sorted as above, easier first) the wave draws from
local WAVES = { { 1, 2, 0.4 }, { 1, 3, 0.7 }, { 2, 5, 1.0 }, { 2, 5, 1.0 }, { 1, 3, 0.6 } }

local LUCIUS_YALAHAR = Position(32892, 31094, 7)
local LUCIUS_REWARD = Position(32440, 31851, 12) -- his old permanent spot (otservbr-npc.xml)
local REWARD = {
	statue = Position(32441, 31848, 12),
	chestOne = Position(32434, 31845, 12), -- 1+ basins
	chestAll = Position(32446, 31843, 12), -- all 10
	wagonIn = Position(32571, 31984, 9), -- ore wagon south-west of the main gate
	landing = Position(32441, 31851, 12),
	wagonOut = Position(32440, 31842, 12), -- the room's own wagon
	flames = { Position(32441, 31854, 12), Position(32441, 31856, 12) },
	exit = Position(32572, 31983, 9),
}
local WAGON_AID = 50260

-- city raid spots (temple of each major city, in every city)
local RAID_TOWNS = { 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 20 }

LIGHTBEARER = LIGHTBEARER or { token = nil, npcIds = {}, rewardOn = false, spirits = {}, stats = { lit = 0, refused = 0, raids = 0, spawned = 0 } }
local L = LIGHTBEARER

local function log(fmt, ...)
	eventLog("lightbearer: " .. fmt, ...)
end

local function store()
	return kv:scoped("lightbearer")
end

local function getWorld()
	local w = store():get("world")
	return type(w) == "table" and w or nil
end

local function setWorld(w)
	local s = store()
	s:set("world", w)
	if s.persist then
		s:persist("world")
	end
end

local function remaining(w, i, now)
	return (tonumber(w["l" .. i]) or 0) + BURN - (now or os.time())
end

local function basinIndexAt(pos)
	for i, b in ipairs(BASINS) do
		if b.pos == pos then
			return i
		end
	end
	return nil
end

local function playerLit(player, occ)
	local v = player:kv():scoped("lightbearer"):get("lit")
	if type(v) == "table" and tonumber(v.occ) == occ then
		return tonumber(v.mask) or 0
	end
	return 0
end

local function bitCount(mask)
	local n = 0
	for i = 1, #BASINS do
		if math.floor(mask / 2 ^ (i - 1)) % 2 == 1 then
			n = n + 1
		end
	end
	return n
end

local function hasBit(mask, i)
	return math.floor(mask / 2 ^ (i - 1)) % 2 == 1
end

-- -----------------------------------------------------------------------------------------------
-- Basins
-- -----------------------------------------------------------------------------------------------
local function basinItem(i)
	local tile = Tile(BASINS[i].pos)
	return tile and tile:getItemById(BASIN_ID) or nil
end

local function describe(item, left)
	if item then
		local mins = math.max(0, math.ceil(left / 60))
		item:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION, string.format("As long as it burns, no hellish creatures can break through the thin layer between our worlds. It will burn for another %d/180 minutes.", mins))
	end
end

local function placeBasins(w)
	local made, now = 0, os.time()
	for i, b in ipairs(BASINS) do
		local item = basinItem(i)
		if not item then
			item = Game.createItem(BASIN_ID, 1, b.pos)
			if item then
				made = made + 1
			else
				eventWarn("lightbearer: could not place the basin at %s (%d,%d,%d)", b.name, b.pos.x, b.pos.y, b.pos.z)
			end
		end
		describe(item, remaining(w, i, now))
	end
	return made
end

local function removeBasins()
	local n = 0
	for i, b in ipairs(BASINS) do
		local item = basinItem(i)
		if item then
			b.pos:sendMagicEffect(CONST_ME_POFF)
			item:remove()
			n = n + 1
		end
	end
	return n
end

-- -----------------------------------------------------------------------------------------------
-- City raids (fail: Essences of Darkness; win: Spirits of Light)
-- -----------------------------------------------------------------------------------------------
local function freeSpot(center, radius)
	for _ = 1, 30 do
		local p = Position(center.x + math.random(-radius, radius), center.y + math.random(-radius, radius), center.z)
		local t = Tile(p)
		if t and t:getGround() and not t:hasFlag(TILESTATE_PROTECTIONZONE) and not t:hasFlag(TILESTATE_BLOCKSOLID) and not t:getTopCreature() then
			return p
		end
	end
	return nil
end

local function cityRaid(monster, perCity)
	local n = 0
	for _, townId in ipairs(RAID_TOWNS) do
		local town = Town(townId)
		local temple = town and town:getTemplePosition()
		if temple then
			for _ = 1, perCity do
				local p = freeSpot(temple, 12)
				local m = p and Game.createMonster(monster, p, false, false)
				if m then
					n = n + 1
					if monster == "Spirit of Light" then
						L.spirits[#L.spirits + 1] = m:getId()
					end
				end
			end
		end
	end
	L.stats.raids = L.stats.raids + 1
	log("raid %s: %d spawned in %d cities", monster, n, #RAID_TOWNS)
	return n
end

-- Spirits of Light cast a small mass healing on the players around them (officially: 0-50).
local function spiritsHeal()
	local keep, healed = {}, 0
	for _, cid in ipairs(L.spirits) do
		local m = Monster(cid)
		if m and not m:isRemoved() then
			keep[#keep + 1] = cid
			local pos = m:getPosition()
			local any = false
			for _, c in ipairs(Game.getSpectators(pos, false, true, 3, 3, 3, 3)) do
				if c:getHealth() < c:getMaxHealth() then
					c:addHealth(math.random(0, 50))
					healed = healed + 1
					any = true
				end
			end
			if any then
				pos:sendMagicEffect(CONST_ME_MAGIC_BLUE)
			end
		end
	end
	L.spirits = keep
	if #keep > 0 then
		addEvent(spiritsHeal, 10000)
	end
	return healed
end

-- -----------------------------------------------------------------------------------------------
-- Basin respawn after a lighting (5 minutes, one wave a minute)
-- -----------------------------------------------------------------------------------------------
local function spawnWave(i, k)
	local b = BASINS[i]
	local wave = WAVES[k]
	local size = math.random(wave[1], wave[2])
	local top = math.max(1, math.floor(#b.mobs * wave[3] + 0.5))
	local names, n = {}, 0
	for _ = 1, size do
		local name = math.random(100) <= UNIQUE_CHANCE and b.unique or b.mobs[math.random(1, top)]
		local p = freeSpot(b.pos, 4)
		if p and MonsterType(name) and Game.createMonster(name, p, false, false) then
			n = n + 1
			names[#names + 1] = name
		end
	end
	L.stats.spawned = L.stats.spawned + n
	log("respawn basin=%d '%s' wave=%d/5 spawned=%d [%s]", i, b.name, k, n, table.concat(names, ","))
end

local function startRespawn(i)
	for k = 1, #WAVES do
		addEvent(function()
			if EventsScheduler.isActive(ID) then
				spawnWave(i, k)
			end
		end, (k - 1) * 60 * 1000)
	end
end

-- -----------------------------------------------------------------------------------------------
-- World state
-- -----------------------------------------------------------------------------------------------
local function newWorld(occ, startTs, rewardUntil)
	local w = { occ = occ, result = RUNNING, failedBasin = 0, failedAt = 0, lastSeen = os.time(), rewardUntil = rewardUntil or 0 }
	for i = 1, #BASINS do
		w["l" .. i] = startTs
		w["n" .. i] = 0
	end
	return w
end

-- the state for the running occurrence (created if this is its first look)
local function currentWorld()
	local win = AnnualEvents.window(ID)
	if not win or win.occ == 0 then
		return nil
	end
	local w = getWorld()
	if not w or tonumber(w.occ) ~= win.occ then
		w = newWorld(win.occ, math.min(os.time(), win.startTs > 0 and win.startTs or os.time()), win.rewardUntil)
		setWorld(w)
		log("new state for occurrence %s: all 10 basins lit at the start", AnnualEvents.formatTime(win.occ))
	end
	return w
end

local function fail(w, i, now)
	w.result, w.failedBasin, w.failedAt = FAILED, i, now
	setWorld(w)
	log("FAILED basin=%d '%s' went out at %s (last lit %s, lightings=%d)", i, BASINS[i].name, AnnualEvents.formatTime(now), AnnualEvents.formatTime(tonumber(w["l" .. i]) or 0), tonumber(w["n" .. i]) or 0)
	removeBasins()
	Game.broadcastMessage("The basin at " .. BASINS[i].name .. " has gone out! Strong demonic creatures have passed the border to our world and invade the Temple of Light! Run, as long as you still can - or fight them, if you dare!", MESSAGE_EVENT_ADVANCE)
	cityRaid("Essence of Darkness", 4)
end

local function summary(w, now, tag)
	local parts, minLeft, minI = {}, math.huge, 0
	for i = 1, #BASINS do
		local left = remaining(w, i, now)
		parts[#parts + 1] = string.format("%d:%d/%d", i, math.max(0, math.ceil(left / 60)), tonumber(w["n" .. i]) or 0)
		if left < minLeft then
			minLeft, minI = left, i
		end
	end
	log("60s %s result=%d occ=%s basins(minLeft/lightings)=[%s] lowest=%d(%dmin) totals lit=%d refused=%d spawned=%d raids=%d", tag, tonumber(w.result) or 0, AnnualEvents.formatTime(tonumber(w.occ) or 0), table.concat(parts, " "), minI, math.max(0, math.ceil(minLeft / 60)), L.stats.lit, L.stats.refused, L.stats.spawned, L.stats.raids)
end

local function tick(token)
	if L.token ~= token or not EventsScheduler.isActive(ID) then
		return
	end
	local w = currentWorld()
	if w and tonumber(w.result) == RUNNING then
		local now = os.time()
		w.lastSeen = now
		for i = 1, #BASINS do
			if remaining(w, i, now) <= 0 then
				fail(w, i, now)
				break
			end
		end
		if tonumber(w.result) == RUNNING then
			setWorld(w)
			placeBasins(w)
		end
		summary(w, now, "tick")
	end
	addEvent(tick, 60 * 1000, token)
end

-- -----------------------------------------------------------------------------------------------
-- Rewards (after a won event, until Nov 30)
-- -----------------------------------------------------------------------------------------------
local function rewardActive(now)
	local w = getWorld()
	now = now or os.time()
	return w and tonumber(w.result) == WON and now < (tonumber(w.rewardUntil) or 0) and not EventsScheduler.isActive(ID), w
end

local LEECH_SUBID = 52202
local function applyLeech(player, w)
	local left = (tonumber(w.rewardUntil) or 0) - os.time()
	if left <= 0 then
		return false
	end
	local c = Condition(CONDITION_ATTRIBUTES, CONDITIONID_DEFAULT)
	c:setParameter(CONDITION_PARAM_SUBID, LEECH_SUBID)
	c:setParameter(CONDITION_PARAM_TICKS, left * 1000)
	c:setParameter(CONDITION_PARAM_SKILL_LIFE_LEECH_AMOUNT, 300) -- 100 = 1 %
	c:setParameter(CONDITION_PARAM_SKILL_MANA_LEECH_AMOUNT, 100)
	player:addCondition(c)
	return true
end

local function setRewardRoom(on)
	local wagon = Tile(REWARD.wagonIn)
	local item = wagon and wagon:getItemById(7131)
	if item then
		if on then
			item:setActionId(WAGON_AID)
		else
			item:removeAttribute(ITEM_ATTRIBUTE_ACTIONID)
		end
	end
	return item ~= nil
end

local function spawnNpc(name, pos)
	local npc = Game.createNpc(name, pos, false, true)
	if npc then
		npc:setMasterPos(pos)
		L.npcIds[#L.npcIds + 1] = npc:getId()
	end
	return npc ~= nil
end

local function removeNpcs()
	for _, cid in ipairs(L.npcIds) do
		local npc = Npc(cid)
		if npc then
			npc:remove()
		end
	end
	L.npcIds = {}
end

local function enterRewardPhase(why)
	local on, w = rewardActive()
	if not on or L.rewardOn then
		return false
	end
	L.rewardOn = true
	removeNpcs()
	spawnNpc("Lucius", LUCIUS_REWARD)
	local wagon = setRewardRoom(true)
	local n = 0
	for _, player in ipairs(Game.getPlayers()) do
		n = n + (applyLeech(player, w) and 1 or 0)
	end
	log("reward phase (%s) until %s: Lucius in the reward room, wagon=%s, leech for %d online player(s)", why, AnnualEvents.formatTime(tonumber(w.rewardUntil) or 0), tostring(wagon), n)
	return true
end

-- -----------------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------------
AnnualEvents.register(ID, {
	onStart = function(ctx)
		setWorld(newWorld(ctx.occ, os.time(), ctx.rewardUntil))
		Game.broadcastMessage("The Lightbearer has begun! Lucius in Yalahar's Magician Quarter calls for Lightbearers: keep all ten basins burning for four days, or darkness will break through.", MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, all 10 basins lit, ends %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs), AnnualEvents.formatTime(ctx.rewardUntil))
	end,
	onActive = function(ctx)
		local w = currentWorld()
		if not w then
			return
		end
		-- downtime does not burn the basins: shift every timer by the gap since the last heartbeat
		local now = os.time()
		local gap = now - (tonumber(w.lastSeen) or now)
		if ctx.boot and gap > 120 and tonumber(w.result) == RUNNING then
			for i = 1, #BASINS do
				w["l" .. i] = (tonumber(w["l" .. i]) or now) + gap
			end
			log("downtime shift: the server was off for %d s, every basin timer moved by it", gap)
		end
		w.lastSeen = now
		setWorld(w)
		L.rewardOn = false
		removeNpcs()
		spawnNpc("Lucius", LUCIUS_YALAHAR)
		local made = tonumber(w.result) == RUNNING and placeBasins(w) or 0
		local token = tostring(now) .. ":" .. math.random(1, 1e6)
		L.token = token
		addEvent(tick, 60 * 1000, token)
		log("active (%s): result=%d basins placed=%d, Lucius in Yalahar", ctx.boot and "boot" or tostring(ctx.reason), tonumber(w.result) or 0, made)
		summary(w, now, ctx.boot and "boot" or "live")
	end,
	onInactive = function()
		L.token = nil
		removeNpcs()
		removeBasins()
	end,
	onEnd = function(ctx)
		L.token = nil
		local w = getWorld()
		removeNpcs()
		removeBasins()
		if not w or tonumber(w.occ) ~= ctx.occ then
			log("ended with no state for occurrence %s", AnnualEvents.formatTime(ctx.occ))
			return
		end
		if tonumber(w.result) == RUNNING then
			w.result = WON
			w.rewardUntil = (ctx.rewardUntil and ctx.rewardUntil > os.time()) and ctx.rewardUntil or (os.time() + 15 * 86400)
			setWorld(w)
			Game.broadcastMessage("The Lightbearers have kept every basin burning! The veil between the worlds holds, and Spirits of Light walk the cities. Lucius awaits you in his reward room near Kazordoon until the end of November.", MESSAGE_EVENT_ADVANCE)
			cityRaid("Spirit of Light", 3)
			addEvent(spiritsHeal, 10000)
			log("WON occurrence %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(w.rewardUntil))
			enterRewardPhase("end")
		else
			log("ended, the world had failed (basin %d)", tonumber(w.failedBasin) or 0)
		end
	end,
})

-- Reward phase at boot (inside the reward days the event itself is no longer active, so no
-- calendar hook runs): after the calendar's own boot evaluation.
local rewardBoot = GlobalEvent("AnnualLightbearerRewardBoot")
function rewardBoot.onStartup()
	addEvent(function()
		if not enterRewardPhase("boot") then
			local w = getWorld()
			if w and not EventsScheduler.isActive(ID) then
				setRewardRoom(false)
			end
		end
	end, 3000)
	return true
end
rewardBoot:register()

local rewardLogin = CreatureEvent("AnnualLightbearerLogin")
function rewardLogin.onLogin(player)
	local on, w = rewardActive()
	if on and applyLeech(player, w) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The Lightbearers kept the light burning: until the end of November you gain 3% life leech, 1% mana leech and 10% more shared party experience.")
	end
	return true
end
rewardLogin:register()

local partyBonus = EventCallback("AnnualLightbearerPartyExp")
function partyBonus.playerOnGainExperience(player, target, exp, rawExp)
	local party = player:getParty()
	if party and party:isSharedExperienceActive() and rewardActive() then
		exp = exp + math.floor(exp * 0.10)
	end
	return exp
end
partyBonus:register()

-- -----------------------------------------------------------------------------------------------
-- The Magical Torch on a basin
-- -----------------------------------------------------------------------------------------------
local torch = Action()
function torch.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not target or not target.getId or not target:isItem() or target:getId() ~= BASIN_ID then
		return false
	end
	local i = basinIndexAt(toPosition)
	if not i then
		return false
	end
	if not EventsScheduler.isActive(ID) then
		player:sendCancelMessage("The basin is cold. The Lightbearer is over.")
		return true
	end
	local w = currentWorld()
	if not w or tonumber(w.result) ~= RUNNING then
		player:sendCancelMessage("It is too late. Darkness has already broken through.")
		return true
	end
	local occ = tonumber(w.occ)
	local mask = playerLit(player, occ)
	if hasBit(mask, i) then
		L.stats.refused = L.stats.refused + 1
		player:sendCancelMessage("You have already lit this basin this year.")
		log("refused player='%s' basin=%d '%s' reason=already_lit mask=%d", player:getName(), i, BASINS[i].name, mask)
		return true
	end
	local now = os.time()
	local before = remaining(w, i, now)
	w["l" .. i] = now
	w["n" .. i] = (tonumber(w["n" .. i]) or 0) + 1
	w.lastSeen = now
	setWorld(w)
	mask = mask + 2 ^ (i - 1)
	local pkv = player:kv():scoped("lightbearer")
	pkv:set("lit", { occ = occ, mask = mask })
	local count = bitCount(mask)
	if count >= #BASINS then
		pkv:set("allTen", occ)
	end
	describe(target, BURN)
	L.stats.lit = L.stats.lit + 1
	local raid = math.random(100) <= RESPAWN_CHANCE
	local text = player:getName() .. " keeps the basin burning for another three hours" .. (raid and ", but creatures of darkness are coming to take over the light!" or ".")
	player:say(text, TALKTYPE_MONSTER_SAY, false, nil, toPosition)
	toPosition:sendMagicEffect(CONST_ME_FIREAREA)
	log("lit player='%s' basin=%d '%s' leftBefore=%dmin lightings=%d playerBasins=%d/10 respawn=%s bot=%s", player:getName(), i, BASINS[i].name, math.max(0, math.ceil(before / 60)), w["n" .. i], count, tostring(raid), tostring(player:isBotPlayer()))
	if raid then
		startRespawn(i)
	end
	return true
end
torch:id(TORCH_ID)
torch:register()

-- -----------------------------------------------------------------------------------------------
-- Reward room: wagon in, statue, chests, way out
-- -----------------------------------------------------------------------------------------------
local wagon = Action()
function wagon.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not rewardActive() then
		return false
	end
	if player:getStorageValue(Storage.WagonTicket) < os.time() then
		player:say("Purchase a weekly ticket from Gewen, Lokur in the post office, The Lukosch brothers or from Brodrosch on the steamboat.", TALKTYPE_MONSTER_SAY)
		return true
	end
	player:getPosition():sendMagicEffect(CONST_ME_TELEPORT)
	player:teleportTo(REWARD.landing)
	REWARD.landing:sendMagicEffect(CONST_ME_TELEPORT)
	log("reward room: player='%s' rode the wagon in", player:getName())
	return true
end
wagon:aid(WAGON_AID)
wagon:register()

local function leaveRoom(player)
	player:getPosition():sendMagicEffect(CONST_ME_TELEPORT)
	player:teleportTo(REWARD.exit)
	REWARD.exit:sendMagicEffect(CONST_ME_TELEPORT)
end

local wagonOut = Action()
function wagonOut.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	leaveRoom(player)
	return true
end
wagonOut:position(REWARD.wagonOut)
wagonOut:register()

local flame = MoveEvent()
function flame.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if player then
		leaveRoom(player)
	end
	return true
end
flame:type("stepin")
flame:position(REWARD.flames[1], REWARD.flames[2])
flame:register()

-- basins this player lit in the occurrence whose rewards run now (0 if none)
local function rewardBasins(player)
	local on, w = rewardActive()
	if not on then
		return 0, nil
	end
	return bitCount(playerLit(player, tonumber(w.occ))), w
end

local function addContainer(player, id, contents)
	local bag = player:addItem(id, 1)
	if not bag then
		return false
	end
	for _, c in ipairs(contents) do
		if c[1] and ItemType(c[1]):getId() ~= 0 then
			bag:addItem(c[1], c[2] or 1)
		end
	end
	return true
end

local statue = Action()
function statue.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local n = rewardBasins(player)
	if n == 0 then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Bearer of Light, touch my feet to receive a fitting reward. You have not lit a single basin this year.")
		return true
	end
	if not AnnualEvents.claim(player, ID, "statue") then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You already received your trophy.")
		return true
	end
	local all = n >= #BASINS
	local trophy = player:addItem(all and 9626 or 9627, 1)
	if trophy then
		trophy:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION, string.format(all and "You read: %s kept all ten fire basins burning and is one of the true lightbearers of this world." or "You read: %s helped to keep the fire basins burning and is one of the lightbearers of this world.", player:getName()))
	end
	player:addAchievement("Keeper of the Flame")
	player:addAchievement("I Did My Part")
	if all then
		player:addAchievement("True Lightbearer")
	end
	toPosition:sendMagicEffect(CONST_ME_HOLYAREA)
	log("reward statue player='%s' basins=%d trophy=%s", player:getName(), n, all and "golden" or "silver")
	return true
end
statue:position(REWARD.statue)
statue:register()

local chestOne = Action()
function chestOne.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local n = rewardBasins(player)
	if n == 0 or not AnnualEvents.claim(player, ID, "chest1") then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, n == 0 and "The chest is locked by a holy light." or "The chest is empty.")
		return true
	end
	player:addItem(9615, 20) -- midnight shards
	addContainer(player, 8860, { { 6299 }, { 3098 }, { 3049 }, { 3053 }, { 6526, 50 }, { 9058, 2 }, { 282 }, { 9057, 30 } })
	log("reward chest1 player='%s' basins=%d", player:getName(), n)
	return true
end
chestOne:position(REWARD.chestOne)
chestOne:register()

local chestAll = Action()
function chestAll.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local n = rewardBasins(player)
	if n < #BASINS or not AnnualEvents.claim(player, ID, "chest10") then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, n < #BASINS and "Only those who lit every basin may open this chest." or "The chest is empty.")
		return true
	end
	local brocade = { { 9615, 10 } }
	local celestial = ItemType("celestial torch")
	local rare = celestial and celestial:getId() ~= 0 and math.random(100) <= 2
	if rare then
		brocade[#brocade + 1] = { celestial:getId() }
	end
	addContainer(player, 8860, brocade)
	addContainer(player, 9605, { { 3048 }, { 3098 }, { 3098 }, { 6499, 50 }, { 9058, 4 }, { 3036 }, { 3028, 40 } })
	local pkv = player:kv():scoped("lightbearer")
	local moon = not pkv:get("moonBackpack")
	if moon then
		local bag = player:addItem(9604, 1)
		local deed = bag and bag:addItem(2834, 1)
		if deed then
			deed:setAttribute(ITEM_ATTRIBUTE_TEXT, "Deed of Ownership\nHaving opened this chest enables you to receive a very special present from Santa this year. Deed does not need to be presented and will not have any effect for other adventurers if passed on.")
		end
		pkv:set("moonBackpack", true)
	end
	log("reward chest10 player='%s' moonBackpack=%s celestialTorch=%s", player:getName(), tostring(moon), tostring(rare))
	return true
end
chestAll:position(REWARD.chestAll)
chestAll:register()

-- Santa's "very special present" (data-otservbr-global/npc/santa_claus.lua asks this).
function LIGHTBEARER.blazebringerEligible(player)
	local occ = tonumber(player:kv():scoped("lightbearer"):get("allTen")) or 0
	local w = getWorld()
	return occ ~= 0 and w ~= nil and tonumber(w.occ) == occ and tonumber(w.result) == WON and (os.time() - occ) < 120 * 86400
end

LIGHTBEARER.BASINS = BASINS
LIGHTBEARER.basinIndexAt = basinIndexAt
LIGHTBEARER.playerLit = playerLit

-- -----------------------------------------------------------------------------------------------
-- /event (lib/command.lua): info, areas (the ten basins), test actions
-- -----------------------------------------------------------------------------------------------

-- read by the GM test actions
AnnualEvents.internals.lightbearer = {
	getWorld = getWorld,
	remaining = remaining,
	playerLit = playerLit,
	bitCount = bitCount,
	fail = fail,
	rewardActive = rewardActive,
	enterRewardPhase = enterRewardPhase,
	ID = ID,
	RUNNING = RUNNING,
	BASINS = BASINS,
}
