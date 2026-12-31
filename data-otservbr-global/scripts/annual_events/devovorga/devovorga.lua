--[[
	Rise of Devovorga ("devovorga" in data/json/eventscheduler/events.json: September 1 -> 7, rewards until the end of September).

	  * Stage 1: an energy gate on Vengoth (32948,31521,7) leads to Devovorga's lair. A Beautiful Girl (Devovorga
	    in human form) waits there; talking to her a few times, some time apart, wakes her: "Devovorga has
	    awoken.", the immortal Devovorga appears. 30 minutes later "Something is rumbling deep underground all
	    over the world.": the five portals work and the five incarnations appear in their lairs: Anmothra (soul,
	    Plains of Havoc, levels 20-40), Irahsae (fury, Drefia, 40-80), Teneshpar (dark knowledge, Folda, 40-160),
	    Chikhaton (power, Edron, 160+), Phrodomo (hatred, Ghostlands, 160+).
	  * Stage 2: all five must be dead at the same time; each comes back 5 minutes after its death ("The <x> of
	    Devovorga has risen again."). Done -> "The incarnations of Devovorga have been thrown back into their
	    abyss! The threat ain't over yet. Watch out!". Not done by the server save -> back to stage 1.
	  * Stage 3, 8-14 hours after the next server save: "The mutation of Devovorga goes on! Fight her back!".
	    Blooms of Doom in the lair; Spawns of Devovorga appear when they die; killing those throws everyone in the
	    lair up to the area above; down the hole again and the Spawns once more. "The mutation of Devovorga has
	    been stopped - but her essence was shattered once again and formed incarnations!": the five again (each
	    kill also brings a Spawn into the lair), all at once -> "The incarnations of Devovorga have been thrown
	    back into their abyss!", the lair is emptied of players, after 5 minutes Blooms of Doom and the Vulnerable
	    Cocoon; the cocoon killed -> "You destroyed Devovorga's cocoon - but not in time to stop her
	    transformation. Kill her - or the world as you know it will end." and Devovorga, vulnerable.
	  * Devovorga dead: the success broadcasts; until the end of September +50 % health and mana regeneration
	    and +15 % experience from Extra Dimensional creatures. Players who contributed enough to the death of
	    Devovorga or an incarnation in its last 60 seconds reach the reward room through the lair's gate and the
	    incarnation portals: Level 20+ statue of Devovorga, stone of insight, a demon backpack (2 tentacle pieces,
	    berserk, mastermind and bullseye potion, red gem); 40+ a demon backpack (4 tentacle pieces, 6 small
	    emeralds, soul orb, solitude charm); 70+ a demon backpack (5 tentacle pieces, 3 giant shimmering pearls,
	    5 gold ingots).
	  * Achievements: Daring Trespasser (enter Devovorga's lair), Teamplayer (enter an incarnation's lair), Slayer
	    of <incarnation>, Cocoon of Doom (a Bloom of Doom), Devovorga's Nemesis, I Did My Part (reward room).

	The map (data-otservbr-global/world/annual_events/devovorga/README.md):
	  * otservbr.otbm already has all six lairs; portals.otbm adds only the five surface portals (skull pillars and
	    the energy gate), loaded at startup while the event is on (area tag "devovorga"). The Vengoth gate and
	    every in-lair gate are on the base map.
	  * Every gate is a position step-in (the gates carry no destination).

	Tunable (chosen here):
	  * the girl wakes after WAKE_TALKS greetings counted at least WAKE_GAP_S apart (any players);
	  * where things stand in the lair: the lair (32911-32936 x 31509-31530, z10) is walled off from the east
	    room the z9 hole drops into, so the Vengoth gate and that hole lead into the chamber, and a magic
	    forcefield at its west end leads out; the girl and Devovorga stand by the cocoon; the "previous area" is
	    the z9 cave next to the hole;
	  * stage 3: 4 Blooms of Doom, 2 Spawns per bloom, then 6 Spawns "once more"; the Cocoon (immune) stands from
	    stage 3 until the Vulnerable Cocoon replaces it; "Devovorga is raging!" at half health;
	  * a restart in the middle of a stage brings that stage's creatures back at full health; the immortal
	    Devovorga stays in the lair until stage 3;
	  * "contributed enough": at least CONTRIB_PCT % of the creature's health in total and a hit in its last 60 s
	    (the Creature damage map keeps the total and the last hit);
	  * the portals refuse players outside their level range; before the rumble they lead nowhere. A server may
	    turn more players back at the Vengoth gate and the portals with Devovorga.turnBack(player) -> true
	    (and keep players out of the login log line with Devovorga.quietLogin(player) -> true);
	  * the reward room is the three treasure-chest rooms west of the lair (z10): the gate sends players to
	    the first room, its 10840 gate leads level 40+ on into the second; chest -> reward:
	    32879,31517 statue, 32891,31499 stone of insight, 32900,31511 the level 20 backpack (level 20+),
	    32905,31497 the level 40 backpack (40+), 32909,31500 the level 70 backpack (70+); once per occurrence each;
	  * the incarnations' corpse (11325, "slain incarnation"), no loot;
	  * a failed event (no kill by the end of the window) has no message.

	State: world KV `devovorga`/`world` = { occ (the start of the event's window), stage (1 asleep, 2 awake,
	  3 mutation), wakes, lastWake, wokeAt, dayEnds (the server save that ends stage 2), rumbled, s2done, s3At,
	  sub, cocoonAt, raged, result (0 running, 1 WON, 2 LOST), rewardUntil, killedAt }. Player KV
	  `devovorga`/`eligible` = occ, `devovorga`/`chest-<key>` = occ. Live creatures are tracked in memory.

	/event start|stop devovorga starts or ends it at once (the portals map loads only at startup).
]]

local ID = "devovorga"
local DIR = DATA_DIRECTORY .. "/world/annual_events/devovorga/"

Devovorga = Devovorga or {}
local D = Devovorga

local WAKE_TALKS = 5
local WAKE_GAP_S = 60
local RUMBLE_S = 30 * 60
local RESPAWN_S = 5 * 60
local COCOON_DELAY_S = 5 * 60
local S3_MIN_H, S3_MAX_H = 8, 14
local CONTRIB_PCT = 1
local CONTRIB_WINDOW_MS = 60 * 1000
local BLOOMS, SPAWNS_PER_BLOOM, SPAWNS_AGAIN = 4, 2, 6
local XP_PCT = 15
local REGEN_SUBID = 52203 -- own subId: never replaces food or another event's regeneration
local TICK_MS = 5000
local EXIT_ITEM = 1949 -- magic forcefield

local function P(x, y, z)
	return Position(x, y, z)
end

local POS = {
	vengothGate = P(32950, 31520, 7),
	vengothLanding = P(32949, 31520, 7),
	chamber = P(32914, 31519, 10),
	exit = P(32911, 31516, 10),
	girl = P(32930, 31516, 10),
	devovorga = P(32931, 31516, 10),
	cocoon = P(32934, 31516, 10),
	above = P(32945, 31513, 9),
	holeLanding = P(32943, 31514, 10),
	rewardA = P(32880, 31511, 10),
	rewardC = P(32903, 31499, 10),
}
D.POS = POS

local BLOOM_SPOTS = { P(32926, 31512, 10), P(32926, 31524, 10), P(32916, 31516, 10), P(32922, 31518, 10) }
local CHAMBER = { x1 = 32911, y1 = 31509, x2 = 32936, y2 = 31530, z = 10 }
-- the whole Vengoth lair (z8-z10 caves, the chamber, the east room) and the reward rooms, for the login check
local LAIR_BOX = { x1 = 32874, y1 = 31494, x2 = 32952, y2 = 31533, z1 = 10, z2 = 10 }

local INC = {
	{ key = "soul", boss = "Anmothra", word = "soul", minLevel = 20, maxLevel = 40, portal = P(32628, 32329, 7), landing = P(32629, 32329, 7), gate = P(32636, 32302, 8), arrival = P(32636, 32303, 8), spawn = P(32637, 32307, 8), box = { 32631, 32302, 32644, 32313, 8 } },
	{ key = "fury", boss = "Irahsae", word = "fury", minLevel = 40, maxLevel = 80, portal = P(32975, 32429, 7), landing = P(32976, 32429, 7), gate = P(32975, 32428, 8), arrival = P(32975, 32427, 8), spawn = P(32968, 32411, 8), box = { 32958, 32396, 32977, 32429, 8 } },
	{ key = "knowledge", boss = "Teneshpar", word = "dark Knowledge", minLevel = 40, maxLevel = 160, portal = P(31964, 31582, 7), landing = P(31965, 31582, 7), gate = P(31952, 31561, 8), arrival = P(31952, 31560, 8), spawn = P(31947, 31541, 8), box = { 31933, 31529, 31959, 31560, 8 } },
	{ key = "power", boss = "Chikhaton", word = "power", minLevel = 160, portal = P(33326, 31741, 7), landing = P(33325, 31741, 7), gate = P(33339, 31728, 8), arrival = P(33339, 31729, 8), spawn = P(33328, 31738, 8), box = { 33317, 31729, 33343, 31746, 8 } },
	{ key = "hatred", boss = "Phrodomo", word = "hatred", minLevel = 160, portal = P(32168, 31829, 7), landing = P(32169, 31829, 7), gate = P(32148, 31845, 8), arrival = P(32149, 31845, 8), spawn = P(32151, 31832, 8), box = { 32146, 31820, 32156, 31846, 8 } },
}
local INC_BY_BOSS, INC_BY_KEY = {}, {}
for _, inc in ipairs(INC) do
	INC_BY_BOSS[inc.boss:lower()] = inc
	INC_BY_KEY[inc.key] = inc
end
D.INC = INC

local REWARD_CHESTS = {
	{ pos = P(32879, 31517, 10), key = "statue", level = 20, name = "a statue of Devovorga", items = { { 4065, 1 } } },
	{ pos = P(32891, 31499, 10), key = "insight", level = 20, name = "a stone of insight", items = { { 21383, 1 } } },
	{ pos = P(32900, 31511, 10), key = "bp20", level = 20, name = "a demon backpack", bag = 9601, items = { { 11666, 2 }, { 7439, 1 }, { 7440, 1 }, { 7443, 1 }, { 3039, 1 } } },
	{ pos = P(32905, 31497, 10), key = "bp40", level = 40, name = "a demon backpack", bag = 9601, items = { { 11666, 4 }, { 3032, 6 }, { 5944, 1 }, { 10345, 1 } } },
	{ pos = P(32909, 31500, 10), key = "bp70", level = 70, name = "a demon backpack", bag = 9601, items = { { 11666, 5 }, { 281, 3 }, { 9058, 5 } } },
}
local REWARD_EXITS = { P(32887, 31516, 10), P(32894, 31515, 10), P(32900, 31498, 10) }
local REWARD_INNER = P(32903, 31510, 10) -- 10840 in the first room -> the second room (level 40+)
local REWARD_INNER_LEVEL = 40

local MSG = {
	awoken = "Devovorga has awoken.",
	rumble = "Something is rumbling deep underground all over the world.",
	thrown2 = "The incarnations of Devovorga have been thrown back into their abyss! The threat ain't over yet. Watch out!",
	mutation = "The mutation of Devovorga goes on! Fight her back!",
	stopped = "The mutation of Devovorga has been stopped - but her essence was shattered once again and formed incarnations!",
	thrown3 = "The incarnations of Devovorga have been thrown back into their abyss!",
	cocoon = "You destroyed Devovorga's cocoon - but not in time to stop her transformation. Kill her - or the world as you know it will end.",
	raging = "Devovorga is raging!",
	loginDay1 = "An unknown evil is dwelling deep under Vengoth and strange portals have appeared all over the world...",
	loginLater = "You might still be able to stop the evil entity that has awoken deep under Vengoth - but there is not much time left!",
	loginStage3 = "The shattered incarnations of Devovorga reassemble step by step. They will rise again sooner or later. Be prepared!",
	won = {
		"Thanks to the mighty and fearless Tibians who drove Devovorga back into her abyss, your regeneration and your experience gain from extra-dimensional creatures have been improved.",
		"You made it - Devovorga, the incredibly powerful weapon sealed deep below Vengoth, was destroyed.",
		"Upon her death, energy was released all over the world.",
		"Until the month ends, it will boost your health and mana regeneration and help your fight against extra-dimensional creatures.",
		"Congratulations, Tibians!",
	},
	-- own wording (no source)
	portalAsleep = "The portal flickers, but it does not lead anywhere yet.",
	portalLevel = "Only adventurers of level %s may pass this portal.",
	notEligible = "You did not contribute enough to Devovorga's defeat to enter the reward room.",
	innerLevel = "Only adventurers of level 40 or higher may pass here.",
}

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("devovorga: " .. fmt, ...))
end

local function warn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format("devovorga: " .. fmt, ...))
end

local fmtTs = AnnualEvents.formatTime

-- the first server save after ts
local function nextServerSave(ts)
	local hour, minute = configManager.getString(configKeys.GLOBAL_SERVER_SAVE_TIME):match("^(%d+):(%d+)")
	local date = os.date("*t", ts)
	date.hour, date.min, date.sec, date.isdst = tonumber(hour) or 0, tonumber(minute) or 0, 0, nil
	local save = os.time(date)
	if save <= ts then
		date.day = date.day + 1
		save = os.time(date)
	end
	return save
end

local function inBox(pos, x1, y1, x2, y2, z1, z2)
	return pos and pos.x >= x1 and pos.x <= x2 and pos.y >= y1 and pos.y <= y2 and pos.z >= z1 and pos.z <= (z2 or z1)
end

-- -----------------------------------------------------------------------------------------
-- World state
-- -----------------------------------------------------------------------------------------
-- the start of the event's window (running, else in its reward days, else the next), 0 = none
local function currentOcc()
	local window = AnnualEvents.window(ID)
	return window and window.occ or 0
end

local function freshWorld(occ)
	return { occ = occ, stage = 1, wakes = 0, lastWake = 0, wokeAt = 0, dayEnds = 0, rumbled = false, s2done = false, s3At = 0, sub = "", cocoonAt = 0, raged = false, result = 0, rewardUntil = 0, killedAt = 0 }
end

local function getWorld()
	local w = kv.scoped(ID):get("world")
	if type(w) ~= "table" then
		w = freshWorld(0)
	end
	for k, v in pairs(freshWorld(0)) do
		if w[k] == nil then
			w[k] = v
		end
	end
	return w
end

local function setWorld(w)
	local k = kv.scoped(ID)
	k:set("world", w)
	if k.persist then
		k:persist("world")
	end
end

local function runningWorld()
	local w = getWorld()
	local occ = currentOcc()
	if occ ~= 0 and w.occ ~= occ and EventsScheduler.isActive(ID) then
		w = freshWorld(occ)
		setWorld(w)
		log("new occurrence %s: stage 1", fmtTs(occ))
	end
	return w
end

function D.rewardActive(now)
	local w = getWorld()
	return w.result == 1 and (now or os.time()) < (tonumber(w.rewardUntil) or 0), w
end

-- -----------------------------------------------------------------------------------------
-- Live creatures (this process): role -> { cid, ... }
-- -----------------------------------------------------------------------------------------
DEVOVORGA_LIVE = DEVOVORGA_LIVE or { roles = {}, incDead = {}, girl = nil, gen = 0 }
local LIVE = DEVOVORGA_LIVE

local function alive(role)
	local list, out = LIVE.roles[role] or {}, {}
	for _, cid in ipairs(list) do
		if Creature(cid) then
			out[#out + 1] = cid
		end
	end
	LIVE.roles[role] = out
	return #out
end

local function clearRole(role)
	for _, cid in ipairs(LIVE.roles[role] or {}) do
		local c = Creature(cid)
		if c then
			c:getPosition():sendMagicEffect(CONST_ME_POFF)
			c:remove()
		end
	end
	LIVE.roles[role] = {}
end

local ROLES = { "invincible", "inc", "bloom", "spawn", "cocoon", "vcocoon", "devovorga" }

local function clearAll()
	for _, r in ipairs(ROLES) do
		clearRole(r)
	end
	if LIVE.girl and Npc(LIVE.girl) then
		Npc(LIVE.girl):remove()
	end
	LIVE.girl = nil
	LIVE.incDead = {}
end

local function spawn(role, name, pos)
	local m = Game.createMonster(name, pos, true, true)
	if not m then
		warn("could not spawn %s at %d,%d,%d", name, pos.x, pos.y, pos.z)
		return nil
	end
	m:registerEvent("DevovorgaDeath")
	LIVE.roles[role] = LIVE.roles[role] or {}
	table.insert(LIVE.roles[role], m:getId())
	m:getPosition():sendMagicEffect(CONST_ME_TELEPORT)
	return m
end

local function freeChamberTile()
	for _ = 1, 60 do
		local pos = P(math.random(CHAMBER.x1 + 2, CHAMBER.x2 - 4), math.random(CHAMBER.y1 + 2, CHAMBER.y2 - 3), CHAMBER.z)
		local tile = Tile(pos)
		if tile and tile:getGround() and not tile:hasFlag(TILESTATE_BLOCKSOLID) and not tile:hasFlag(TILESTATE_TELEPORT) and tile:getCreatureCount() == 0 then
			return pos
		end
	end
	return POS.chamber
end

local function spawnSpawns(n, around)
	local made = 0
	for _ = 1, n do
		if spawn("spawn", "Spawn of Devovorga", around or freeChamberTile()) then
			made = made + 1
		end
	end
	return made
end

local function placeGirl()
	if LIVE.girl and Npc(LIVE.girl) then
		return
	end
	local npc = Game.createNpc("A Beautiful Girl", POS.girl, false, true)
	if npc then
		npc:setMasterPos(POS.girl)
		LIVE.girl = npc:getId()
		log("A Beautiful Girl placed at %d,%d,%d", POS.girl.x, POS.girl.y, POS.girl.z)
	end
end

local function removeGirl()
	if LIVE.girl and Npc(LIVE.girl) then
		Npc(LIVE.girl):getPosition():sendMagicEffect(CONST_ME_MORTAREA)
		Npc(LIVE.girl):remove()
	end
	LIVE.girl = nil
end

local function spawnIncarnation(inc, announce)
	-- one per lair
	for _, cid in ipairs(LIVE.roles.inc or {}) do
		local m = Monster(cid)
		if m and m:getName():lower() == inc.boss:lower() then
			return m
		end
	end
	local m = spawn("inc", inc.boss, inc.spawn)
	LIVE.incDead[inc.key] = nil
	if m and announce then
		Game.broadcastMessage(string.format("The %s of Devovorga has risen again.", inc.word), MESSAGE_EVENT_ADVANCE)
	end
	return m
end

local function spawnAllIncarnations()
	for _, inc in ipairs(INC) do
		spawnIncarnation(inc, false)
	end
	log("the five incarnations are up (%d alive)", alive("inc"))
end

local function placeExit()
	local tile = Tile(POS.exit)
	if tile and not tile:getItemById(EXIT_ITEM) then
		Game.createItem(EXIT_ITEM, 1, POS.exit)
	end
end

local function removeExit()
	local tile = Tile(POS.exit)
	local it = tile and tile:getItemById(EXIT_ITEM)
	if it then
		it:remove()
	end
end

local function playersInChamber()
	local out = {}
	for _, p in ipairs(Game.getPlayers()) do
		if inBox(p:getPosition(), CHAMBER.x1, CHAMBER.y1, CHAMBER.x2, CHAMBER.y2, CHAMBER.z) then
			out[#out + 1] = p
		end
	end
	return out
end

local function throwUp()
	local n = 0
	for _, p in ipairs(playersInChamber()) do
		p:teleportTo(POS.above)
		n = n + 1
	end
	POS.above:sendMagicEffect(CONST_ME_TELEPORT)
	log("%d player(s) thrown out of the lair to the cave above", n)
	return n
end

-- -----------------------------------------------------------------------------------------
-- Stages
-- -----------------------------------------------------------------------------------------
local function stageText(w)
	if w.result == 1 then
		return "WON"
	elseif w.result == 2 then
		return "LOST"
	end
	if w.stage == 1 then
		return string.format("1 asleep (wakes %d/%d)", w.wakes, WAKE_TALKS)
	elseif w.stage == 2 then
		if w.s2done then
			return string.format("2 done, stage 3 at %s", fmtTs(w.s3At))
		end
		return w.rumbled and "2 incarnations" or string.format("2 awake, rumble at %s", fmtTs(w.wokeAt + RUMBLE_S))
	end
	return "3 (" .. tostring(w.sub) .. ")"
end

-- the world's creatures for the stored state (boot, live start, after a GM change)
local function materialise(w)
	clearAll()
	if w.result ~= 0 then
		return
	end
	if w.stage == 1 then
		placeGirl()
	elseif w.stage == 2 then
		spawn("invincible", "Devovorga (Invincible)", POS.devovorga)
		if w.rumbled and not w.s2done then
			spawnAllIncarnations()
		end
	elseif w.stage == 3 then
		if w.sub == "blooms" then
			spawn("cocoon", "Cocoon", POS.cocoon)
			for _, p in ipairs(BLOOM_SPOTS) do
				spawn("bloom", "Bloom of Doom", p)
			end
		elseif w.sub == "spawns" then
			spawn("cocoon", "Cocoon", POS.cocoon)
			spawnSpawns(SPAWNS_AGAIN)
		elseif w.sub == "incarn" or w.sub == "cocoonWait" then
			spawn("cocoon", "Cocoon", POS.cocoon)
			if w.sub == "incarn" then
				spawnAllIncarnations()
			end
		elseif w.sub == "cocoon" then
			spawn("vcocoon", "Vulnerable Cocoon", POS.cocoon)
			for _, p in ipairs(BLOOM_SPOTS) do
				spawn("bloom", "Bloom of Doom", p)
			end
		elseif w.sub == "devovorga" then
			spawn("devovorga", "Devovorga", POS.devovorga)
		end
	end
	log("materialised: %s", stageText(w))
end

function D.wake(w, why)
	w = w or runningWorld()
	if w.stage ~= 1 or w.result ~= 0 then
		return false
	end
	w.stage, w.wokeAt, w.dayEnds, w.rumbled = 2, os.time(), nextServerSave(os.time()), false
	setWorld(w)
	removeGirl()
	spawn("invincible", "Devovorga (Invincible)", POS.devovorga)
	Game.broadcastMessage(MSG.awoken, MESSAGE_EVENT_ADVANCE)
	log("Devovorga has awoken (%s); the rumble at %s", why or "?", fmtTs(w.wokeAt + RUMBLE_S))
	return true
end

function D.rumble(w, why)
	w = w or runningWorld()
	if w.stage ~= 2 or w.rumbled or w.result ~= 0 then
		return false
	end
	w.rumbled = true
	setWorld(w)
	Game.broadcastMessage(MSG.rumble, MESSAGE_EVENT_ADVANCE)
	spawnAllIncarnations()
	log("rumble (%s): the portals work", why or "?")
	return true
end

local function startStage3(w, why)
	w.stage, w.sub, w.raged = 3, "blooms", false
	setWorld(w)
	clearAll()
	spawn("cocoon", "Cocoon", POS.cocoon)
	for _, p in ipairs(BLOOM_SPOTS) do
		spawn("bloom", "Bloom of Doom", p)
	end
	Game.broadcastMessage(MSG.mutation, MESSAGE_EVENT_ADVANCE)
	log("stage 3 (%s): %d blooms of doom around the cocoon", why or "?", alive("bloom"))
end

local function cocoonPhase(w, why)
	w.sub = "cocoon"
	setWorld(w)
	clearRole("cocoon")
	spawn("vcocoon", "Vulnerable Cocoon", POS.cocoon)
	for _, p in ipairs(BLOOM_SPOTS) do
		spawn("bloom", "Bloom of Doom", p)
	end
	log("the vulnerable cocoon and %d blooms of doom (%s)", alive("bloom"), why or "?")
end

-- all five incarnations dead at the same time?
local function incarnationsDown()
	local now = os.time()
	for _, inc in ipairs(INC) do
		local t = LIVE.incDead[inc.key]
		if not t or now - t > RESPAWN_S then
			return false
		end
	end
	return alive("inc") == 0
end

local function onIncarnationsDown(w)
	if w.stage == 2 then
		w.s2done = true
		w.s3At = nextServerSave(os.time()) + math.random(S3_MIN_H * 3600, S3_MAX_H * 3600)
		setWorld(w)
		Game.broadcastMessage(MSG.thrown2, MESSAGE_EVENT_ADVANCE)
		log("stage 2 done: the incarnations fell together; stage 3 at %s", fmtTs(w.s3At))
	elseif w.stage == 3 and w.sub == "incarn" then
		w.sub, w.cocoonAt = "cocoonWait", os.time() + COCOON_DELAY_S
		setWorld(w)
		Game.broadcastMessage(MSG.thrown3, MESSAGE_EVENT_ADVANCE)
		throwUp()
		log("stage 3: the incarnations fell together again; the cocoon at %s", fmtTs(w.cocoonAt))
	end
end

-- -----------------------------------------------------------------------------------------
-- Participation and the win
-- -----------------------------------------------------------------------------------------
local function contributors(creature)
	local out = {}
	local maxHp = math.max(1, creature:getMaxHealth())
	local now = systemTime()
	for cid, e in pairs(creature:getDamageMap() or {}) do
		local p = Player(cid)
		if p and (tonumber(e.total) or 0) * 100 >= maxHp * CONTRIB_PCT and now - (tonumber(e.ticks) or 0) <= CONTRIB_WINDOW_MS then
			out[#out + 1] = p
		end
	end
	return out
end

local function award(player, name)
	if not player:hasAchievement(name) then
		player:addAchievement(name)
	end
end

function D.isEligible(player)
	local w = getWorld()
	return w.occ ~= 0 and player:kv():scoped(ID):get("eligible") == w.occ
end

local function makeEligible(player, why)
	local w = getWorld()
	if w.occ == 0 or player:kv():scoped(ID):get("eligible") == w.occ then
		return
	end
	player:kv():scoped(ID):set("eligible", w.occ)
	log("%s contributed (%s): reward room access", player:getName(), why)
end

local function applyRegen(player)
	local on, w = D.rewardActive()
	if not on then
		return false
	end
	local remaining = (tonumber(w.rewardUntil) or 0) - os.time()
	local vocation = player:getVocation()
	if remaining <= 0 or not vocation then
		return false
	end
	local hg, mg = vocation:getHealthGainAmount() or 0, vocation:getManaGainAmount() or 0
	if hg <= 0 and mg <= 0 then
		return false
	end
	-- the vocation's own gain at half the rate = +50 %
	local c = Condition(CONDITION_REGENERATION, CONDITIONID_COMBAT)
	c:setParameter(CONDITION_PARAM_SUBID, REGEN_SUBID)
	c:setParameter(CONDITION_PARAM_TICKS, remaining * 1000)
	if hg > 0 then
		c:setParameter(CONDITION_PARAM_HEALTHGAIN, hg)
		c:setParameter(CONDITION_PARAM_HEALTHTICKS, (vocation:getHealthGainTicks() or 1000) * 2)
	end
	if mg > 0 then
		c:setParameter(CONDITION_PARAM_MANAGAIN, mg)
		c:setParameter(CONDITION_PARAM_MANATICKS, (vocation:getManaGainTicks() or 1000) * 2)
	end
	player:addCondition(c)
	return true
end
D.applyRegen = applyRegen

-- the reward's end for a win now: the window's reward days, else 23 days
local function rewardEnd()
	local window = AnnualEvents.window(ID)
	return (window and (tonumber(window.rewardUntil) or 0) > os.time()) and window.rewardUntil or (os.time() + 23 * 86400)
end

local function win(w)
	w.result, w.killedAt = 1, os.time()
	w.rewardUntil = rewardEnd()
	w.sub = "won"
	setWorld(w)
	clearAll()
	for _, line in ipairs(MSG.won) do
		Game.broadcastMessage(line, MESSAGE_EVENT_ADVANCE)
	end
	local n = 0
	for _, p in ipairs(Game.getPlayers()) do
		if applyRegen(p) then
			n = n + 1
		end
	end
	log("Devovorga is dead: WON, rewards until %s (regeneration for %d online)", fmtTs(w.rewardUntil), n)
end

-- -----------------------------------------------------------------------------------------
-- Deaths
-- -----------------------------------------------------------------------------------------
local death = CreatureEvent("DevovorgaDeath")
function death.onDeath(creature, corpse, killer, mostDamageKiller)
	local name = creature:getName():lower()
	local w = runningWorld()
	local inc = INC_BY_BOSS[name]
	local who = contributors(creature)
	if inc then
		for _, p in ipairs(who) do
			award(p, "Slayer of " .. inc.boss)
			makeEligible(p, inc.boss)
		end
		LIVE.incDead[inc.key] = os.time()
		log("%s died (%d contributor(s)); stage %s", inc.boss, #who, stageText(w))
		addEvent(function()
			if incarnationsDown() then
				onIncarnationsDown(runningWorld())
			end
		end, 100)
		if w.stage == 3 and w.sub == "incarn" then
			spawnSpawns(1)
		end
		return true
	end
	if name == "bloom of doom" then
		for _, p in ipairs(who) do
			award(p, "Cocoon of Doom")
		end
		if w.stage == 3 and w.sub == "blooms" then
			local pos = creature:getPosition()
			addEvent(function()
				spawnSpawns(SPAWNS_PER_BLOOM, Position(pos))
			end, 100)
		end
		log("a bloom of doom died (%d contributor(s))", #who)
	elseif name == "vulnerable cocoon" then
		addEvent(function()
			local ww = runningWorld()
			if ww.stage == 3 and ww.sub == "cocoon" then
				ww.sub, ww.raged = "devovorga", false
				setWorld(ww)
				Game.broadcastMessage(MSG.cocoon, MESSAGE_EVENT_ADVANCE)
				spawn("devovorga", "Devovorga", POS.devovorga)
				log("the vulnerable cocoon fell: Devovorga is vulnerable")
			end
		end, 100)
	elseif name == "devovorga" then
		for _, p in ipairs(who) do
			award(p, "Devovorga's Nemesis")
			makeEligible(p, "Devovorga")
		end
		log("Devovorga died (%d contributor(s))", #who)
		addEvent(function()
			win(runningWorld())
		end, 100)
	end
	-- stage 3 sub-phase ends when its creatures are gone
	addEvent(function()
		local ww = runningWorld()
		if ww.stage ~= 3 or ww.result ~= 0 then
			return
		end
		if ww.sub == "blooms" and alive("bloom") == 0 and alive("spawn") == 0 then
			throwUp()
			ww.sub = "spawns"
			setWorld(ww)
			local n = spawnSpawns(SPAWNS_AGAIN)
			log("stage 3: blooms and spawns down, %d spawns of devovorga once more", n)
		elseif ww.sub == "spawns" and alive("spawn") == 0 then
			ww.sub = "incarn"
			setWorld(ww)
			Game.broadcastMessage(MSG.stopped, MESSAGE_EVENT_ADVANCE)
			spawnAllIncarnations()
		end
	end, 300)
	return true
end
death:register()

-- -----------------------------------------------------------------------------------------
-- The tick: rumble, respawns, the day reset, stage 3, the cocoon, the rage
-- -----------------------------------------------------------------------------------------
local function tick()
	if not EventsScheduler.isActive(ID) then
		return
	end
	local w = runningWorld()
	local now = os.time()
	if w.result ~= 0 then
		return
	end
	if w.stage == 2 and not w.s2done and w.dayEnds ~= 0 and now >= w.dayEnds then
		-- not done by the server save: back to stage 1
		local old = w
		w = freshWorld(old.occ)
		setWorld(w)
		materialise(w)
		log("stage 2 not done by the server save: back to stage 1")
		return
	end
	if w.stage == 2 and not w.rumbled and now >= w.wokeAt + RUMBLE_S then
		D.rumble(w, "30 minutes")
	end
	if (w.stage == 2 and w.rumbled and not w.s2done) or (w.stage == 3 and w.sub == "incarn") then
		for _, inc in ipairs(INC) do
			local t = LIVE.incDead[inc.key]
			if t and now - t >= RESPAWN_S then
				spawnIncarnation(inc, true)
				log("%s respawned", inc.boss)
			end
		end
	end
	if w.stage == 2 and w.s2done and w.s3At > 0 and now >= w.s3At then
		startStage3(w, "timer")
	end
	if w.stage == 3 and w.sub == "cocoonWait" and now >= w.cocoonAt then
		cocoonPhase(w, "5 minutes")
	end
	if w.stage == 3 and w.sub == "devovorga" and not w.raged then
		for _, cid in ipairs(LIVE.roles.devovorga or {}) do
			local m = Monster(cid)
			if m and m:getHealth() * 2 <= m:getMaxHealth() then
				w.raged = true
				setWorld(w)
				Game.broadcastMessage(MSG.raging, MESSAGE_EVENT_ADVANCE)
				log("Devovorga is raging")
			end
		end
	end
end

local function startTick()
	LIVE.gen = LIVE.gen + 1
	local gen = LIVE.gen
	local function loop()
		if gen ~= LIVE.gen then
			return
		end
		local ok, err = pcall(tick)
		if not ok then
			warn("tick failed: %s", tostring(err))
		end
		addEvent(loop, TICK_MS)
	end
	addEvent(loop, TICK_MS)
end

-- -----------------------------------------------------------------------------------------
-- The girl
-- -----------------------------------------------------------------------------------------
function D.onGirlGreet(npc, player)
	if not EventsScheduler.isActive(ID) then
		return
	end
	local w = runningWorld()
	if w.stage ~= 1 or w.result ~= 0 then
		return
	end
	local now = os.time()
	if now - (tonumber(w.lastWake) or 0) < WAKE_GAP_S then
		log("girl greeted by %s (not counted, %d/%d)", player:getName(), w.wakes, WAKE_TALKS)
		return
	end
	w.wakes, w.lastWake = w.wakes + 1, now
	setWorld(w)
	log("girl greeted by %s: %d/%d", player:getName(), w.wakes, WAKE_TALKS)
	if w.wakes >= WAKE_TALKS then
		addEvent(function()
			D.wake(runningWorld(), "talked awake")
		end, 3000)
	end
end

-- -----------------------------------------------------------------------------------------
-- Gates (position step-ins)
-- -----------------------------------------------------------------------------------------
local function pushBack(player, fromPosition, text)
	if text then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
	end
	player:teleportTo(fromPosition, true)
	fromPosition:sendMagicEffect(CONST_ME_TELEPORT)
end

local function travel(player, to, why)
	local from = player:getPosition()
	player:teleportTo(to)
	from:sendMagicEffect(CONST_ME_TELEPORT)
	to:sendMagicEffect(CONST_ME_TELEPORT)
	log("%s %s", player:getName(), why)
end

local function toRewardRoom(player)
	award(player, "I Did My Part")
	travel(player, POS.rewardA, "entered the reward room")
end

-- Devovorga.turnBack(player) (optional, set by the server): true turns the player back at the Vengoth
-- gate and the portals without a word
local function turnedBack(player)
	return D.turnBack ~= nil and D.turnBack(player) == true
end

-- the reward room through any gate while the world reward runs; false = not handled
local function rewardGate(player, fromPosition)
	if not D.rewardActive() then
		return false
	end
	if D.isEligible(player) then
		toRewardRoom(player)
	else
		pushBack(player, fromPosition, MSG.notEligible)
		log("%s refused at a gate: not eligible", player:getName())
	end
	return true
end

-- a way OUT (a lair gate, the chamber exit) while the world reward runs: an eligible character goes on to the
-- reward room, anyone else leaves as usual. Only the ways IN refuse (rewardGate): refusing here would trap a
-- non-eligible character in a lair once the event was won
local function rewardExitGate(player)
	if D.rewardActive() and D.isEligible(player) then
		toRewardRoom(player)
		return true
	end
	return false
end

local vengothGate = MoveEvent()
function vengothGate.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	if turnedBack(player) then
		pushBack(player, fromPosition)
		return true
	end
	if rewardGate(player, fromPosition) then
		return true
	end
	if not EventsScheduler.isActive(ID) or getWorld().result ~= 0 then
		pushBack(player, fromPosition, MSG.portalAsleep)
		return true
	end
	runningWorld()
	award(player, "Daring Trespasser")
	travel(player, POS.chamber, "entered Devovorga's lair")
	return true
end
vengothGate:type("stepin")
vengothGate:position(POS.vengothGate)
vengothGate:register()

local lairExit = MoveEvent()
function lairExit.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	if rewardExitGate(player) then
		return true
	end
	travel(player, POS.vengothLanding, "left Devovorga's lair")
	return true
end
lairExit:type("stepin")
lairExit:position(POS.exit)
lairExit:register()

-- the z9 hole drops into the east room, which is walled off from the chamber: on into the chamber
local hole = MoveEvent()
function hole.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not EventsScheduler.isActive(ID) then
		return true
	end
	travel(player, POS.chamber, "dropped into Devovorga's lair")
	return true
end
hole:type("stepin")
hole:position(POS.holeLanding)
hole:register()

local portal = MoveEvent()
function portal.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	local inc
	for _, i in ipairs(INC) do
		if i.portal == position then
			inc = i
			break
		end
	end
	if not inc then
		return true
	end
	if turnedBack(player) then
		pushBack(player, fromPosition)
		return true
	end
	if rewardGate(player, fromPosition) then
		return true
	end
	local w = getWorld()
	if not EventsScheduler.isActive(ID) or w.result ~= 0 or w.stage ~= 3 and not (w.stage == 2 and w.rumbled) then
		pushBack(player, fromPosition, MSG.portalAsleep)
		log("%s at the %s portal: not working yet", player:getName(), inc.key)
		return true
	end
	local level = player:getLevel()
	if level < inc.minLevel or (inc.maxLevel and level > inc.maxLevel) then
		pushBack(player, fromPosition, string.format(MSG.portalLevel, inc.maxLevel and (inc.minLevel .. "-" .. inc.maxLevel) or (inc.minLevel .. "+")))
		log("%s at the %s portal: level %d refused", player:getName(), inc.key, level)
		return true
	end
	award(player, "Teamplayer")
	travel(player, inc.arrival, "entered the " .. inc.key .. " lair")
	return true
end
portal:type("stepin")
for _, inc in ipairs(INC) do
	portal:position(inc.portal)
end
portal:register()

local lairGate = MoveEvent()
function lairGate.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	for _, inc in ipairs(INC) do
		if inc.gate == position then
			if rewardExitGate(player) then
				return true
			end
			travel(player, inc.landing, "left the " .. inc.key .. " lair")
			return true
		end
	end
	return true
end
lairGate:type("stepin")
for _, inc in ipairs(INC) do
	lairGate:position(inc.gate)
end
lairGate:register()

local rewardExit = MoveEvent()
function rewardExit.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if player then
		travel(player, POS.vengothLanding, "left the reward room")
	end
	return true
end
rewardExit:type("stepin")
for _, p in ipairs(REWARD_EXITS) do
	rewardExit:position(p)
end
rewardExit:register()

local rewardInner = MoveEvent()
function rewardInner.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player then
		return true
	end
	if player:getLevel() < REWARD_INNER_LEVEL then
		pushBack(player, fromPosition, MSG.innerLevel)
		return true
	end
	travel(player, POS.rewardC, "entered the inner reward room")
	return true
end
rewardInner:type("stepin")
rewardInner:position(REWARD_INNER)
rewardInner:register()

-- -----------------------------------------------------------------------------------------
-- Reward chests
-- -----------------------------------------------------------------------------------------
-- once per occurrence, keyed to the world's occurrence: the reward room stays open until the month ends,
-- past the event's own reward days
local function chestClaimed(player, key)
	local occ = getWorld().occ
	return occ ~= 0 and player:kv():scoped(ID):get("chest-" .. key) == occ
end

local function claimChest(player, key)
	player:kv():scoped(ID):set("chest-" .. key, getWorld().occ)
end

local chest = Action()
function chest.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local c
	for _, r in ipairs(REWARD_CHESTS) do
		if r.pos == toPosition or r.pos == fromPosition then
			c = r
			break
		end
	end
	if not c then
		return false
	end
	if not D.isEligible(player) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The chest is locked.")
		return true
	end
	if player:getLevel() < c.level then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You need level %d to open this chest.", c.level))
		return true
	end
	if chestClaimed(player, c.key) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The chest is empty.")
		log("%s: the %s chest is empty (taken in this occurrence)", player:getName(), c.key)
		return true
	end
	local reward
	if c.bag then
		reward = Game.createItem(c.bag, 1)
		for _, it in ipairs(c.items) do
			reward:addItem(it[1], it[2])
		end
	else
		reward = Game.createItem(c.items[1][1], c.items[1][2])
	end
	local ret = player:addItemEx(reward)
	if ret ~= RETURNVALUE_NOERROR then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You have found %s. It is too heavy for you or you have no room for it.", c.name))
		log("%s could not carry the %s reward (%d)", player:getName(), c.key, ret)
		return true
	end
	claimChest(player, c.key)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You have found %s.", c.name))
	log("%s took the %s reward", player:getName(), c.key)
	return true
end
for _, r in ipairs(REWARD_CHESTS) do
	chest:position(r.pos)
end
chest:register()

-- -----------------------------------------------------------------------------------------
-- World reward: +15 % experience from Extra Dimensional creatures, +50 % regeneration
-- -----------------------------------------------------------------------------------------
function D.expFor(target, gained)
	if gained <= 0 or not target or not D.rewardActive() then
		return gained
	end
	local monster = target.getMonster and target:getMonster()
	local mType = monster and monster:getType()
	if mType and mType:Bestiaryrace() == BESTY_RACE_EXTRA_DIMENSIONAL then
		return math.floor(gained * (100 + XP_PCT) / 100)
	end
	return gained
end

local exp = EventCallback("DevovorgaExperience")
function exp.playerOnGainExperience(player, target, gained, rawExp)
	return D.expFor(target, gained)
end
exp:register()

-- -----------------------------------------------------------------------------------------
-- Login: the stage messages, the reward, and nobody left in a lair outside the window
-- -----------------------------------------------------------------------------------------
local function inAnyLair(pos)
	if inBox(pos, LAIR_BOX.x1, LAIR_BOX.y1, LAIR_BOX.x2, LAIR_BOX.y2, LAIR_BOX.z1, LAIR_BOX.z2) then
		return POS.vengothLanding
	end
	for _, inc in ipairs(INC) do
		local b = inc.box
		if inBox(pos, b[1], b[2], b[3], b[4], b[5]) then
			return inc.landing
		end
	end
	return nil
end

local login = CreatureEvent("DevovorgaLogin")
function login.onLogin(player)
	local active = EventsScheduler.isActive(ID)
	local rewardOn, w = D.rewardActive()
	local texts = {}
	if rewardOn then
		for _, line in ipairs(MSG.won) do
			texts[#texts + 1] = line
		end
		applyRegen(player)
	elseif active then
		w = runningWorld()
		if w.result == 0 then
			if w.stage == 3 or w.s2done then
				texts[1] = MSG.loginStage3
			elseif w.stage == 2 then
				texts[1] = MSG.rumble
			else
				local win_ = AnnualEvents.window(ID)
				local first = win_ and os.time() < nextServerSave(win_.startTs)
				texts[1] = first and MSG.loginDay1 or MSG.loginLater
			end
		end
	end
	for _, t in ipairs(texts) do
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, t)
	end
	if #texts > 0 and not (D.quietLogin and D.quietLogin(player)) then
		log("login message to %s: %s", player:getName(), texts[1]:sub(1, 60))
	end
	-- in a lair with the event over (no reward room either): out to the portal
	local pos = player:getPosition()
	local out = inAnyLair(pos)
	if out and not active and not rewardOn then
		player:teleportTo(out)
		log("%s logged in inside a Devovorga lair (%d,%d,%d) outside the event: moved to %d,%d,%d", player:getName(), pos.x, pos.y, pos.z, out.x, out.y, out.z)
	end
	return true
end
login:register()

-- -----------------------------------------------------------------------------------------
-- The schedule
-- -----------------------------------------------------------------------------------------
function D.mapLoaded()
	return AnnualEvents.overlayLoaded(ID)
end

-- the end of an occurrence (the startup after it, or a GM stop): a world not won by then has lost
local function finish()
	local w = getWorld()
	if w.result == 0 then
		w.result = 2
		setWorld(w)
	end
	clearAll()
	removeExit()
	log("ended: %s", w.result == 1 and "WON" or "LOST")
end

AnnualEvents.register(ID, {
	overlay = {
		area = "devovorga",
		map = DIR .. "portals.otbm",
	},
	onStart = function(ctx)
		setWorld(freshWorld(ctx.occ))
		Game.broadcastMessage(MSG.loginDay1, MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s, rewards until %s", fmtTs(ctx.occ), fmtTs(ctx.endTs), fmtTs(ctx.rewardUntil))
	end,
	onActive = function(ctx)
		local w = runningWorld()
		placeExit()
		materialise(w)
		startTick()
		addEvent(function()
			log("active (%s): %s, portals overlay %s", ctx.boot and "boot" or tostring(ctx.reason), stageText(getWorld()), D.mapLoaded() and "loaded" or "not loaded in this process")
		end, 3000)
	end,
	onInactive = function()
		LIVE.gen = LIVE.gen + 1
		finish()
	end,
	onEnd = function()
		-- a later occurrence may already run (its own onStart starts a fresh world)
		if not EventsScheduler.isActive(ID) then
			finish()
		end
	end,
})

-- the event's locals, for the server's own tools (GM commands)
AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals[ID] = {
	LIVE = LIVE,
	ROLES = ROLES,
	CHAMBER = CHAMBER,
	LAIR_BOX = LAIR_BOX,
	REWARD_CHESTS = REWARD_CHESTS,
	EXIT_ITEM = EXIT_ITEM,
	getWorld = getWorld,
	setWorld = setWorld,
	runningWorld = runningWorld,
	freshWorld = freshWorld,
	currentOcc = currentOcc,
	stageText = stageText,
	alive = alive,
	materialise = materialise,
	startStage3 = startStage3,
	cocoonPhase = cocoonPhase,
	rewardEnd = rewardEnd,
}
