--[[
	A Pirate's Death to Me (the pirate world task, "the Ghost Captain's journeys").

	Official behaviour:
	  * Friday -> Monday (server save to server save) when that Friday is the 18th-23rd of a month, not in March,
	    September or October; in February and June only the 18th-20th (A Piece of Cake / Bewitched take the later
	    Fridays); no premium, no level (8 recommended);
	  * Smaralda south of the Thais lighthouse: "soul seeing" reveals one of five soul marks (arrow, rock, rope, rune,
	    torch) for the cycle; "join" hands out the Scum Bag; the glowing switches in her house tell your mark again;
	    "trade" sells a new Scum Bag for 500 gp; "journeys" counts the world's successful journeys;
	  * spectral scum raid Thais, Carlin, Ab'dendriel and Liberty Bay every 2 hours from the server save ("Spectral scum
	    is invading the towns! Ask a fortune teller for help!"); "use" the bag on one to catch it ("ZZzzizzle!", the
	    blue electricity effect); five caught: "You've caught enough scum."; a full bag still makes them vanish;
	  * five caught + "join" again: the crystal ball in Smaralda's house takes you to the Ghost Captain (the cave under
	    Calcanea); four players with the SAME soul mark stand on the glowing switches, one pulls the lever: the ship;
	  * 2 minutes to reach your deck, then a 5-minute journey; the ship has 40 health: marauding pirate bats from the
	    north (15, killed with the telescopes), a burnt-down spirit flame (10, the purple flame on the middle deck kept
	    alive by elemental charges carried to the matching shrine; vortices and grates discharge you), ghost rats'
	    holes on the lowest deck (4, ghost duster + emergency kit found in its north-east corner), the ship core (a
	    "quite high" amount when it dies; the soul spark heals it when led to it, "do not kill" the spark);
	    sloth wraiths (paralyse, invulnerable, vanish on a vortex);
	  * each success: 20 platinum coins and a Pirate's Surprise in a Pirate Bag; Ghost Sailor (1), Spectral Traveller
	    (5), Nether Pirate (10), Scourge of Death (50 successes); 50 journeys of the world: 10 % more experience from
	    23 undead creatures, "+5 days of rewards".

	The ship, the Ghost Captain's cave and Smaralda's tent are the event map
	data-otservbr-global/world/annual_events/pirates_death/pirates_death.otbm (README there), loaded at a server start on a day
	the event is on and never removed. Nothing leads to the cave or the ship but the crystal ball and the lever. The
	script reads the event objects (switches, lever, exit, vortices, grates, deck) from the loaded map.

	Own defaults (not published):
	  * RAID_PER_TOWN 8 scum within 12 tiles of each town's temple (not in a protection zone or a house); a raid
	    replaces the previous one's scum; a raid also at the event's activation when none ran in the last 2 hours;
	  * the soul mark lasts the occurrence ("the next cycle"); 5 scum are used up per journey; the Scum Bag counts per
	    occurrence; arrow/rope/rune/torch mark texts (only ROCK's is published);
	  * one ship at a time ("the ship is already at sea"); CREW 4 (official; LIVE.crew changes it for tests);
	  * the journey: PREP_S 120, RUN_S 300, health 40 (official); bats every 14-22 s in one of four lanes north
	    of the upper deck, one tile every 1.5 s, the collision at the north rail; the core: 1000 health, 60-140 damage
	    every 3-6 s, the spark heals 45 a second within 2 tiles of it, a dead core costs 20-30 and is whole again; the
	    flame burns 30 s per charge, out for 10 s ("for a while"); a charge lasts 20 s; a grate also makes you drunk
	    4 s ("confuse you temporarily"); a sloth wraith every 40 s, at most 2; a ghost rat every 6 s, at most 5; a rat
	    gnaws its tile every 8 s: crack -> deep crack -> water leaks in (the 4 damage, the tile stays sea for the
	    journey); the kit mends a crack; a killed soul spark comes back after 20 s;
	  * the shrines' places and elements (fire at the north cabin wall, energy south, earth at the stern), the four
	    telescopes on the north rail, the flame at the bow's west corner, the arrival on the upper deck, the way out of
	    the cave (the yellow niche: a teleport to Smaralda), the cave's books;
	  * the world bonus starts with the 50th journey and lasts until the window's reward end (event end + 5 days),
	    stored in the world KV.

	State: world KV `pirates_death`/`world` = { occ, journeys, raidK, raidAt, blessed, rewardUntil }.
	Players: KV `pirates_death` `mark` { occ, mark }, `scum` { occ, n }, `bag` occ, `joined` occ, `journeys` (lifetime).
]]

local ID = "pirates_death"
local DIR = DATA_DIRECTORY .. "/world/annual_events/pirates_death/"

PiratesDeath = PiratesDeath or {}
local PD = PiratesDeath

-- -----------------------------------------------------------------------------------------
-- Numbers
-- -----------------------------------------------------------------------------------------
local RAID_EVERY_S = 2 * 3600
local RAID_PER_TOWN = 8
local RAID_RADIUS = 12
local RAID_TOWNS = { "Thais", "Carlin", "Ab'Dendriel", "Liberty Bay" }
local SCUM_NEEDED = 5
local SCUM_BAG_PRICE = 500
local CREW_OFFICIAL = 4
local PREP_S, RUN_S = 120, 300
local SHIP_HP = 40
local BAT_DMG, FLAME_DMG, LEAK_DMG = 15, 10, 4
local CORE_DMG_MIN, CORE_DMG_MAX = 20, 30
local BAT_EVERY_MIN, BAT_EVERY_MAX, BAT_STEP_MS = 14, 22, 1500
local CORE_HP, CORE_HIT_MIN, CORE_HIT_MAX, CORE_HIT_EVERY_MIN, CORE_HIT_EVERY_MAX = 1000, 60, 140, 3, 6
local SPARK_HEAL, SPARK_RANGE, SPARK_RESPAWN_S = 45, 2, 20
local FLAME_BURN_S, FLAME_OUT_S, CHARGE_S, GRATE_DRUNK_MS = 30, 10, 20, 4000
local WRAITH_EVERY_S, WRAITH_MAX = 40, 2
local RAT_EVERY_S, RAT_MAX, GNAW_EVERY_S = 6, 5, 8
local JOURNEYS_TO_BLESS = 50
local UNDEAD_EXP_PCT = 10
local REWARD_PLATINUM = 20
local TICK_MS = 500

-- -----------------------------------------------------------------------------------------
-- Items, action ids
-- -----------------------------------------------------------------------------------------
local SCUM_BAG, DUSTER, KIT = 12237, 12123, 12128
local SURPRISE, PIRATE_BAG, PLATINUM = 14751, 5927, 3035
local CRYSTAL_BALL, BOOK = 9105, 2821
local SWITCH_OFF, SWITCH_ON = 10145, 10146
local LEVER_OFF, LEVER_ON = 2772, 2773
local EXIT_TP, TELESCOPE, BAT = 1949, 938, 12246
local VORTEX, GRATE, FLAME, FLAME_OUT = 12135, 12065, 1959, 11378
local CRACK1, CRACK2, LEAK = 6284, 6290, 4597
-- the deck planks of the map (footage: plain dark planks); a mended leak becomes DECK
local DECK = 8308
local DECK_IDS = { [8308] = true, [8309] = true, [8310] = true, [8311] = true, [8312] = true }

local AID = {
	ball = 52501,
	tentSwitch = 52502,
	caveSwitch = 52503,
	lever = 52504,
	exit = 52505,
	telescope = 52506,
	charge = 52507,
	shrine = 52508,
	vortex = 52509,
	grate = 52510,
}

local function P(x, y, z)
	return Position(x, y, z)
end

local POS = {
	smaralda = P(32235, 32295, 7),
	tentOut = P(32235, 32297, 7),
	ball = P(32230, 32293, 7),
	captain = P(32169, 32305, 8),
	cabinCaptain = P(32214, 32312, 11),
	caveArrive = P(32169, 32313, 8),
	exitTo = P(32236, 32296, 7),
	core = P(32205, 32312, 12),
	sparkStart = P(32198, 32312, 12),
	flame = P(32195, 32312, 13),
	charge = P(32196, 32312, 13),
	kit = P(32220, 32307, 14),
	duster = P(32219, 32307, 14),
	upper = P(32212, 32312, 12),
	middle = P(32200, 32313, 13),
	lower = P(32212, 32313, 14),
	cabin = P(32215, 32313, 11),
}
local TENT = { x1 = 32228, y1 = 32291, x2 = 32233, y2 = 32298, z = 7, door = P(32233, 32296, 7) }
local SHIP_BOX = { x1 = 32188, y1 = 32298, x2 = 32226, y2 = 32322, z1 = 11, z2 = 14 }
local SKY = { y1 = 32300, y2 = 32305, z = 12, rail = 32306 }
local LANES = { 32201, 32205, 32209, 32213 }
local TELESCOPES = {}
for i, x in ipairs(LANES) do
	TELESCOPES[i] = P(x, 32307, 12)
end
local SHRINES = {
	{ pos = P(32205, 32309, 13), id = 12136, elem = "fire" },
	{ pos = P(32204, 32316, 13), id = 12238, elem = "energy" },
	{ pos = P(32217, 32317, 13), id = 12242, elem = "earth" },
}
local ELEM = {
	fire = { look = 49, effect = CONST_ME_FIREAREA, name = "fire" },
	energy = { look = 293, effect = CONST_ME_ENERGYAREA, name = "energy" },
	earth = { look = 301, effect = CONST_ME_SMALLPLANTS, name = "earth" },
}
local ELEMS = { "fire", "energy", "earth" }

local MARKS = { "arrow", "rock", "rope", "rune", "torch" }
local MARK_TEXT = {
	rock = "You are marked by the ROCK. Stoical you will endure the hazards around you. Take your time, wait and endure. ... Problems will come and go as the seasons do without your interference. In the end, against all odds, you will still be there. Be patient, be strong, be resilient. ... Be aware though that in the long run it is not a single event of great pressure that might crush you, but the steady wearing of your strength by forces that might go mostly unnoticed but are as persistent as yourself.",
	arrow = "You are marked by the ARROW. Swift and straight you will fly towards your goals. Aim well, for once loosed you cannot turn back.",
	rope = "You are marked by the ROPE. You bind together what would fall apart. Others will rely on you, so do not let them slip.",
	rune = "You are marked by the RUNE. Secrets and power are written in your fate. Read the signs around you and use them wisely.",
	torch = "You are marked by the TORCH. You will light the way through the darkness. Keep your flame alive, whatever the wind may bring.",
}

-- the official list of the boosted creatures
local UNDEAD = {}
for _, n in ipairs({ "Ghoul", "Skeleton", "Demon Skeleton", "Ghost", "Mummy", "Vampire", "Banshee", "Lich", "Crypt Shambler", "Bonebeast", "Pirate Skeleton", "Pirate Ghost", "Undead Dragon", "Lost Soul", "Betrayed Wraith", "Spectre", "Skeleton Warrior", "Grim Reaper", "Vampire Bride", "Zombie", "Undead Mine Worker", "Souleater", "Undead Cavebear" }) do
	UNDEAD[n:lower()] = true
end

local MSG = {
	raid = "Spectral scum is invading the towns! Ask a fortune teller for help!",
	zz = "ZZzzizzle!",
	enough = "You've caught enough scum.",
	bat = "The ship took 15 damage due to marauding pirate bats!",
	flame = "The ship took 10 damage due to a burnt down spirit flame!",
	rat = "The ship took 4 damage due to spirit rat investation!",
	blessed = "The Ghost Captain has found some peace this month: undead creatures give 10% more experience!",
}

-- -----------------------------------------------------------------------------------------
-- Helpers
-- -----------------------------------------------------------------------------------------
local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("pirates_death: " .. fmt, ...))
end

-- PD.staysOut(player), optional: true for a player who does not take part (Smaralda, the crystal ball and the
-- lever refuse them)
local function staysOut(player)
	return PD.staysOut ~= nil and PD.staysOut(player) == true
end

local function inBox(pos, b)
	return pos and pos.x >= b.x1 and pos.x <= b.x2 and pos.y >= b.y1 and pos.y <= b.y2 and pos.z >= b.z1 and pos.z <= b.z2
end

local function fmtPos(p)
	return p and string.format("%d,%d,%d", p.x, p.y, p.z) or "-"
end

local function key(p)
	return p.x .. "," .. p.y .. "," .. p.z
end

local function now()
	return os.time()
end

local function nowMs()
	return systemTime()
end

local function placeItem(pos, id)
	local tile = Tile(pos)
	if not tile then
		return nil
	end
	return tile:getItemById(id) or Game.createItem(id, 1, pos)
end

local function removeItem(pos, id)
	local tile = Tile(pos)
	local it = tile and tile:getItemById(id)
	if it then
		it:remove()
		return true
	end
	return false
end

local function topPlayer(pos)
	local tile = Tile(pos)
	local c = tile and tile:getTopCreature()
	return c and c:getPlayer() or nil
end

-- -----------------------------------------------------------------------------------------
-- World state
-- -----------------------------------------------------------------------------------------
local function currentWindow()
	return AnnualEvents.window(ID)
end

local function currentOcc()
	local w = currentWindow()
	return w and w.occ or 0
end

local function freshWorld(occ)
	return { occ = occ, journeys = 0, raidK = -1, raidAt = 0, blessed = false, rewardUntil = 0 }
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
		local keep = w
		w = freshWorld(occ)
		-- a blessing of the previous occurrence runs out on its own; carry it over
		if keep.blessed and (tonumber(keep.rewardUntil) or 0) > now() then
			w.prevRewardUntil = keep.rewardUntil
		end
		setWorld(w)
		log("new occurrence %s", AnnualEvents.formatTime(occ))
	end
	return w
end

function PD.bonusActive()
	local w = getWorld()
	local t = now()
	return (w.blessed and t < (tonumber(w.rewardUntil) or 0)) or t < (tonumber(w.prevRewardUntil) or 0)
end

function PD.undeadExpFor(name, gained)
	if name and UNDEAD[name:lower()] and PD.bonusActive() then
		return math.floor(gained * (100 + UNDEAD_EXP_PCT) / 100)
	end
	return gained
end

-- -----------------------------------------------------------------------------------------
-- Player state
-- -----------------------------------------------------------------------------------------
local function pkv(player)
	return player:kv():scoped(ID)
end

local function getMark(player)
	local v = pkv(player):get("mark")
	if type(v) == "table" and v.occ == currentOcc() and v.mark then
		return v.mark
	end
	return nil
end

local function setMark(player, mark)
	pkv(player):set("mark", { occ = currentOcc(), mark = mark })
end

local function getScum(player)
	local v = pkv(player):get("scum")
	if type(v) == "table" and v.occ == currentOcc() then
		return tonumber(v.n) or 0
	end
	return 0
end

local function setScum(player, n)
	pkv(player):set("scum", { occ = currentOcc(), n = n })
end

local function joined(player)
	return pkv(player):get("joined") == currentOcc() and currentOcc() ~= 0
end

local function lifetimeJourneys(player)
	return tonumber(pkv(player):get("journeys")) or 0
end

-- -----------------------------------------------------------------------------------------
-- Live state (this process)
-- -----------------------------------------------------------------------------------------
PD_LIVE = PD_LIVE or { built = false, gen = 0, npcs = {}, scums = {}, journey = nil, crew = CREW_OFFICIAL }
local LIVE = PD_LIVE

-- The event objects, read from the loaded event map (pirates_death.otbm) the first time they are needed.
local CAVE_SWITCHES, LEVER_POS, EXIT_POS = {}, nil, nil
local VORTICES, GRATES, DECK_TILES = {}, {}, { [11] = {}, [12] = {}, [13] = {}, [14] = {} }
local CAVE_BOX = { x1 = 32158, y1 = 32298, x2 = 32178, y2 = 32319, z1 = 8, z2 = 8 }

-- -----------------------------------------------------------------------------------------
-- The map: scanned once per process (the .otbm is loaded at a server start on an event day)
-- -----------------------------------------------------------------------------------------
local function scanMap()
	if LIVE.built then
		return true
	end
	if not AnnualEvents.overlayLoaded(ID) or not Tile(POS.caveArrive) then
		return false
	end
	CAVE_SWITCHES, LEVER_POS, EXIT_POS = {}, nil, nil
	VORTICES, GRATES, DECK_TILES = {}, {}, { [11] = {}, [12] = {}, [13] = {}, [14] = {} }
	for _, box in ipairs({ CAVE_BOX, SHIP_BOX }) do
		for z = box.z1, box.z2 do
			for y = box.y1, box.y2 do
				for x = box.x1, box.x2 do
					local pos = P(x, y, z)
					local tile = Tile(pos)
					local g = tile and tile:getGround()
					if g then
						local gid = g:getId()
						local items = tile:getItems() or {}
						if gid == SWITCH_OFF then
							CAVE_SWITCHES[#CAVE_SWITCHES + 1] = pos
						elseif gid == GRATE then
							GRATES[#GRATES + 1] = pos
						elseif DECK_IDS[gid] and #items == 0 and DECK_TILES[z] and not (pos == POS.charge) then
							DECK_TILES[z][#DECK_TILES[z] + 1] = pos
						end
						for _, it in ipairs(items) do
							local id = it:getId()
							if id == LEVER_OFF or id == LEVER_ON then
								LEVER_POS = pos
							elseif id == EXIT_TP and z == CAVE_BOX.z1 then
								EXIT_POS = pos
							elseif id == VORTEX then
								VORTICES[#VORTICES + 1] = pos
							end
						end
					end
				end
			end
		end
	end
	table.sort(CAVE_SWITCHES, function(a, b)
		return a.x < b.x
	end)
	-- the sky north of the upper deck: ground-less tiles the bats fly over (not map content)
	for _, x in ipairs(LANES) do
		for y = SKY.y1, SKY.y2 do
			local pos = P(x, y, SKY.z)
			if not Tile(pos) then
				Game.createTile(pos, true)
			end
		end
	end
	LIVE.built = true
	log("event map read: %d switches, lever %s, exit %s, %d vortices, %d grates, deck %d/%d/%d/%d", #CAVE_SWITCHES, fmtPos(LEVER_POS), fmtPos(EXIT_POS), #VORTICES, #GRATES, #DECK_TILES[11], #DECK_TILES[12], #DECK_TILES[13], #DECK_TILES[14])
	return true
end

-- -----------------------------------------------------------------------------------------
-- NPCs
-- -----------------------------------------------------------------------------------------
local NPCS = {
	{ key = "smaralda", name = "Smaralda", pos = POS.smaralda },
	{ key = "captain", name = "Ghost Captain", pos = POS.captain },
	{ key = "cabin", name = "Ghost Captain", pos = POS.cabinCaptain },
}

local function npcUp(k)
	return LIVE.npcs[k] ~= nil and Npc(LIVE.npcs[k]) ~= nil
end

local function placeNpcs()
	for _, n in ipairs(NPCS) do
		-- the Ghost Captains stand on the event map: placed once it is in (scanSoon)
		if not npcUp(n.key) and Tile(n.pos) then
			local npc = Game.createNpc(n.name, n.pos, false, true)
			if npc then
				npc:setMasterPos(n.pos)
				LIVE.npcs[n.key] = npc:getId()
				log("%s placed at %s", n.name, fmtPos(n.pos))
			else
				logger.warn("[Annual Events] {}", string.format("pirates_death: could not place %s at %s", n.name, fmtPos(n.pos)))
			end
		end
	end
end

local function removeNpcs()
	for k, cid in pairs(LIVE.npcs) do
		local npc = Npc(cid)
		if npc then
			npc:remove()
		end
		LIVE.npcs[k] = nil
	end
end

-- -----------------------------------------------------------------------------------------
-- Spectral scum raids
-- -----------------------------------------------------------------------------------------
local function townByName(name)
	for _, t in ipairs(Game.getTowns()) do
		if t:getName():lower() == name:lower() then
			return t
		end
	end
	return nil
end

local function clearScum()
	local n = 0
	for _, cid in ipairs(LIVE.scums) do
		local m = Monster(cid)
		if m then
			m:remove()
			n = n + 1
		end
	end
	LIVE.scums = {}
	return n
end

local function scumAlive()
	local n = 0
	for _, cid in ipairs(LIVE.scums) do
		if Monster(cid) then
			n = n + 1
		end
	end
	return n
end

local function raid(why)
	local old = clearScum()
	local per = {}
	for _, name in ipairs(RAID_TOWNS) do
		local town = townByName(name)
		local spawned = 0
		if town then
			local t = town:getTemplePosition()
			for _ = 1, RAID_PER_TOWN * 25 do
				if spawned >= RAID_PER_TOWN then
					break
				end
				local pos = P(t.x + math.random(-RAID_RADIUS, RAID_RADIUS), t.y + math.random(-RAID_RADIUS, RAID_RADIUS), t.z)
				local tile = Tile(pos)
				if tile and tile:isWalkable(false, false, false, false, true) and not tile:hasFlag(TILESTATE_PROTECTIONZONE) and not tile:getHouse() and not tile:getTopCreature() then
					local m = Game.createMonster("Spectral Scum", pos, false, true)
					if m then
						LIVE.scums[#LIVE.scums + 1] = m:getId()
						spawned = spawned + 1
					end
				end
			end
		end
		per[#per + 1] = string.format("%s=%d", name, spawned)
	end
	Game.broadcastMessage(MSG.raid, MESSAGE_EVENT_ADVANCE)
	log("raid (%s): %s (%d old scum gone)", why, table.concat(per, " "), old)
end

local function raidTick()
	local win = currentWindow()
	if not win or not win.active or not win.startTs or win.startTs == 0 then
		return
	end
	local w = runningWorld()
	local k = math.floor((now() - win.startTs) / RAID_EVERY_S)
	if k > w.raidK then
		w.raidK, w.raidAt = k, now()
		setWorld(w)
		raid("k=" .. k)
	end
end

-- -----------------------------------------------------------------------------------------
-- The journey
-- -----------------------------------------------------------------------------------------
local function crewPlayers(j)
	local out = {}
	for cid in pairs(j.crew) do
		local p = Player(cid)
		if p and inBox(p:getPosition(), SHIP_BOX) then
			out[#out + 1] = p
		end
	end
	return out
end

local function crewSay(j, text, kind)
	for _, p in ipairs(crewPlayers(j)) do
		p:sendTextMessage(kind or MESSAGE_EVENT_ADVANCE, text)
	end
end

local function damageShip(j, n, why, text)
	j.hp = j.hp - n
	j.damage[why] = (j.damage[why] or 0) + n
	crewSay(j, text)
	crewSay(j, string.format("Ship health: %d/%d.", math.max(0, j.hp), SHIP_HP), MESSAGE_STATUS)
	log("journey %d: ship -%d (%s), health %d/%d", j.n, n, why, math.max(0, j.hp), SHIP_HP)
end

local function removeList(list)
	for _, cid in ipairs(list or {}) do
		local m = Monster(cid)
		if m then
			m:remove()
		end
	end
end

local function aliveList(list)
	local out = {}
	for _, cid in ipairs(list or {}) do
		if Monster(cid) then
			out[#out + 1] = cid
		end
	end
	return out
end

local function clearCharge(player)
	local j = LIVE.journey
	if j then
		j.charges[player:getId()] = nil
	end
	player:removeCondition(CONDITION_OUTFIT)
end

local function setFlame(lit)
	local tile = Tile(POS.flame)
	if not tile then
		return
	end
	if lit then
		removeItem(POS.flame, FLAME_OUT)
		placeItem(POS.flame, FLAME)
	else
		removeItem(POS.flame, FLAME)
		placeItem(POS.flame, FLAME_OUT)
	end
end

local function clearShip(j)
	removeList(j and j.wraiths)
	removeList(j and j.rats)
	removeList(j and { j.core, j.spark } or {})
	for _, x in ipairs(LANES) do
		for y = SKY.y1, SKY.y2 do
			removeItem(P(x, y, SKY.z), BAT)
		end
	end
	removeItem(POS.flame, FLAME)
	removeItem(POS.flame, FLAME_OUT)
	for _, p in ipairs(DECK_TILES[14]) do
		local tile = Tile(p)
		if tile then
			removeItem(p, CRACK1)
			removeItem(p, CRACK2)
			local g = tile:getGround()
			if g and g:getId() == LEAK then
				g:transform(DECK)
			end
		end
	end
	-- the duster and the kit left lying anywhere on the ship
	for z = SHIP_BOX.z1, SHIP_BOX.z2 do
		for _, p in ipairs(DECK_TILES[z]) do
			removeItem(p, DUSTER)
			removeItem(p, KIT)
		end
	end
end

local function sendOut(p, to, why)
	clearCharge(p)
	p:removeCondition(CONDITION_DRUNK)
	p:removeCondition(CONDITION_PARALYZE)
	p:teleportTo(to or POS.caveArrive)
	p:getPosition():sendMagicEffect(CONST_ME_TELEPORT)
	log("%s sent to %s (%s)", p:getName(), fmtPos(to or POS.caveArrive), why)
end

local function bless(w, why)
	if w.blessed then
		return false
	end
	local win = currentWindow()
	w.blessed = true
	w.rewardUntil = (win and (tonumber(win.rewardUntil) or 0) > now()) and win.rewardUntil or (now() + 5 * 86400)
	setWorld(w)
	Game.broadcastMessage(MSG.blessed, MESSAGE_EVENT_ADVANCE)
	log("world blessed (%s): %d journeys, undead +%d %% experience until %s", why, w.journeys, UNDEAD_EXP_PCT, AnnualEvents.formatTime(w.rewardUntil))
	return true
end

local function reward(p)
	local n = lifetimeJourneys(p) + 1
	pkv(p):set("journeys", n)
	p:addItem(PLATINUM, REWARD_PLATINUM)
	local bag = p:addItem(PIRATE_BAG, 1)
	local c = bag and Container(bag:getUniqueId())
	if c then
		c:addItem(SURPRISE, 1)
	else
		p:addItem(SURPRISE, 1)
	end
	for _, a in ipairs({ { 1, "Ghost Sailor" }, { 5, "Spectral Traveller" }, { 10, "Nether Pirate" }, { 50, "Scourge of Death" } }) do
		if n >= a[1] and not p:hasAchievement(a[2]) then
			p:addAchievement(a[2])
		end
	end
	p:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("The journey was a success! You received %d platinum coins and a pirate bag. This was your journey number %d.", REWARD_PLATINUM, n))
	return n
end

local function endJourney(result, why)
	local j = LIVE.journey
	if not j then
		return false
	end
	LIVE.journey = nil
	local crew = crewPlayers(j)
	local names = {}
	local w = runningWorld()
	if result == "success" then
		w.journeys = w.journeys + 1
		setWorld(w)
		for _, p in ipairs(crew) do
			names[#names + 1] = string.format("%s(%d)", p:getName(), reward(p))
		end
		if w.journeys >= JOURNEYS_TO_BLESS then
			bless(w, "journey " .. w.journeys)
		end
	else
		for _, p in ipairs(crew) do
			names[#names + 1] = p:getName()
			p:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The ship could not take any more damage. The Ghost Captain has to gather new strength before the next try.")
		end
	end
	for _, p in ipairs(crew) do
		sendOut(p, POS.caveArrive, "journey " .. result)
	end
	clearShip(j)
	local dmg = {}
	for k, v in pairs(j.damage) do
		dmg[#dmg + 1] = k .. "=" .. v
	end
	table.sort(dmg)
	log("journey %d %s (%s): health %d/%d, damage %s, crew %s, world %d/%d journeys", j.n, result:upper(), why, math.max(0, j.hp), SHIP_HP, #dmg > 0 and table.concat(dmg, ",") or "none", #names > 0 and table.concat(names, " ") or "-", w.journeys, JOURNEYS_TO_BLESS)
	return true
end

local function spawnAt(name, list, tries)
	for _ = 1, tries or 20 do
		local pos = list[math.random(#list)]
		local tile = pos and Tile(pos)
		if tile and not tile:getTopCreature() and tile:isWalkable(false, false, false, false, true) then
			local m = Game.createMonster(name, pos, false, true)
			if m then
				return m
			end
		end
	end
	return nil
end

local function spawnCore(j)
	removeList({ j.core })
	local m = Game.createMonster("Ship Core", POS.core, false, true)
	j.core = m and m:getId() or nil
	return m
end

local function spawnSpark(j)
	removeList({ j.spark })
	local m = Game.createMonster("Soul Spark", POS.sparkStart, false, true)
	j.spark = m and m:getId() or nil
	j.sparkDeadAt = nil
	return m
end

local function startRun(j)
	j.phase = "run"
	j.runAt = nowMs()
	j.deadline = j.runAt + RUN_S * 1000
	j.flameUntil = nowMs() + FLAME_BURN_S * 1000
	j.flameOutUntil = nil
	setFlame(true)
	j.nextBat = nowMs() + math.random(BAT_EVERY_MIN, BAT_EVERY_MAX) * 1000
	j.nextCoreHit = nowMs() + math.random(CORE_HIT_EVERY_MIN, CORE_HIT_EVERY_MAX) * 1000
	j.nextWraith = nowMs() + WRAITH_EVERY_S * 1000
	j.nextRat = nowMs()
	j.nextGnaw = nowMs() + GNAW_EVERY_S * 1000
	crewSay(j, "The ship sets sail into the netherworld! Keep her afloat for 5 minutes.")
	log("journey %d: sails (run %d s)", j.n, RUN_S)
end

-- PD.startJourney(players, why): the crew is already checked; teleports them to the upper deck.
function PD.startJourney(players, why)
	if LIVE.journey then
		return false, "the ship is already at sea"
	end
	if not scanMap() then
		return false, "the ship is not in this process (the event map loads at a server start on an event day)"
	end
	LIVE.journeyN = (LIVE.journeyN or 0) + 1
	local j = { n = LIVE.journeyN, crew = {}, phase = "prep", startAt = nowMs(), deadline = nowMs() + PREP_S * 1000, hp = SHIP_HP, damage = {}, charges = {}, bats = {}, wraiths = {}, rats = {}, holes = {} }
	LIVE.journey = j
	clearShip(nil)
	local names = {}
	for i, p in ipairs(players) do
		j.crew[p:getId()] = true
		names[#names + 1] = p:getName()
		p:teleportTo(P(POS.upper.x - 1 + (i - 1) % 3, POS.upper.y - 1 + math.floor((i - 1) / 3), POS.upper.z))
		p:getPosition():sendMagicEffect(CONST_ME_TELEPORT)
		p:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Welcome aboard! You have 2 minutes to go to your deck before the journey starts.")
	end
	placeItem(POS.kit, KIT)
	placeItem(POS.duster, DUSTER)
	spawnCore(j)
	spawnSpark(j)
	log("journey %d started (%s): crew %s, prep %d s, core %s, spark %s", j.n, why, table.concat(names, " "), PREP_S, j.core and "up" or "missing", j.spark and "up" or "missing")
	return true
end

local function batTick(j)
	local t = nowMs()
	if t >= j.nextBat then
		j.nextBat = t + math.random(BAT_EVERY_MIN, BAT_EVERY_MAX) * 1000
		local lane = math.random(#LANES)
		if not j.bats[lane] then
			j.bats[lane] = { y = SKY.y1, at = t }
			placeItem(P(LANES[lane], SKY.y1, SKY.z), BAT)
			log("journey %d: bat in lane %d", j.n, lane)
		end
	end
	for lane, b in pairs(j.bats) do
		if t - b.at >= BAT_STEP_MS then
			removeItem(P(LANES[lane], b.y, SKY.z), BAT)
			b.y, b.at = b.y + 1, t
			if b.y >= SKY.rail then
				j.bats[lane] = nil
				P(LANES[lane], SKY.rail, SKY.z):sendMagicEffect(CONST_ME_EXPLOSIONHIT)
				damageShip(j, BAT_DMG, "bat", MSG.bat)
			else
				placeItem(P(LANES[lane], b.y, SKY.z), BAT)
			end
		end
	end
end

local function coreTick(j)
	local core = j.core and Monster(j.core)
	if not core then
		spawnCore(j)
		return
	end
	local spark = j.spark and Monster(j.spark)
	if not spark then
		if not j.sparkDeadAt then
			j.sparkDeadAt = nowMs()
			log("journey %d: the soul spark is gone", j.n)
		elseif nowMs() - j.sparkDeadAt >= SPARK_RESPAWN_S * 1000 then
			spawnSpark(j)
		end
	elseif spark:getPosition():getDistance(POS.core) <= SPARK_RANGE and spark:getPosition().z == POS.core.z then
		local h = math.min(core:getMaxHealth(), core:getHealth() + math.floor(SPARK_HEAL * TICK_MS / 1000))
		core:setHealth(h)
		j.healed = (j.healed or 0) + 1
	end
	if nowMs() >= j.nextCoreHit then
		j.nextCoreHit = nowMs() + math.random(CORE_HIT_EVERY_MIN, CORE_HIT_EVERY_MAX) * 1000
		local h = core:getHealth() - math.random(CORE_HIT_MIN, CORE_HIT_MAX)
		POS.core:sendMagicEffect(CONST_ME_MORTAREA)
		if h <= 0 then
			core:setHealth(core:getMaxHealth())
			local n = math.random(CORE_DMG_MIN, CORE_DMG_MAX)
			damageShip(j, n, "core", string.format("The ship took %d damage because its core was destroyed!", n))
		else
			core:setHealth(h)
		end
	end
end

local function flameTick(j)
	local t = nowMs()
	if j.flameOutUntil then
		if t >= j.flameOutUntil then
			j.flameOutUntil = nil
			j.flameUntil = t + FLAME_BURN_S * 1000
			setFlame(true)
			log("journey %d: the purple flame burns again", j.n)
		end
	elseif t >= j.flameUntil then
		j.flameOutUntil = t + FLAME_OUT_S * 1000
		setFlame(false)
		damageShip(j, FLAME_DMG, "flame", MSG.flame)
	end
	for cid, c in pairs(j.charges) do
		if t >= c.untilMs then
			local p = Player(cid)
			j.charges[cid] = nil
			if p then
				p:removeCondition(CONDITION_OUTFIT)
				p:sendTextMessage(MESSAGE_STATUS, "Your elemental charge has faded.")
			end
		end
	end
	if t >= j.nextWraith then
		j.nextWraith = t + WRAITH_EVERY_S * 1000
		j.wraiths = aliveList(j.wraiths)
		if #j.wraiths < WRAITH_MAX then
			local m = spawnAt("Sloth Wraith", DECK_TILES[13])
			if m then
				j.wraiths[#j.wraiths + 1] = m:getId()
				log("journey %d: a sloth wraith at %s", j.n, fmtPos(m:getPosition()))
			end
		end
	end
end

local function gnaw(j, rat)
	local pos = rat:getPosition()
	local tile = Tile(pos)
	local g = tile and tile:getGround()
	if not g or not DECK_IDS[g:getId()] or #(tile:getItems() or {}) > 0 and not tile:getItemById(CRACK1) and not tile:getItemById(CRACK2) then
		return
	end
	if tile:getItemById(CRACK2) then
		removeItem(pos, CRACK2)
		-- water leaks in: push the rat (and anyone) off first
		for _, c in ipairs(tile:getCreatures() or {}) do
			for _, d in ipairs({ DIRECTION_NORTH, DIRECTION_SOUTH, DIRECTION_EAST, DIRECTION_WEST }) do
				local np = Position(pos)
				np:getNextPosition(d)
				local nt = Tile(np)
				if nt and nt:isWalkable(false, false, false, false, true) then
					c:teleportTo(np, true)
					break
				end
			end
		end
		g:transform(LEAK)
		pos:sendMagicEffect(CONST_ME_WATERSPLASH)
		j.holes[key(pos)] = 3
		damageShip(j, LEAK_DMG, "rat", MSG.rat)
	elseif tile:getItemById(CRACK1) then
		removeItem(pos, CRACK1)
		Game.createItem(CRACK2, 1, pos)
		j.holes[key(pos)] = 2
	else
		Game.createItem(CRACK1, 1, pos)
		j.holes[key(pos)] = 1
	end
end

local function ratTick(j)
	local t = nowMs()
	j.rats = aliveList(j.rats)
	if t >= j.nextRat then
		j.nextRat = t + RAT_EVERY_S * 1000
		if #j.rats < RAT_MAX then
			local m = spawnAt("Ghost Rat", DECK_TILES[14])
			if m then
				j.rats[#j.rats + 1] = m:getId()
			end
		end
	end
	if t >= j.nextGnaw then
		j.nextGnaw = t + GNAW_EVERY_S * 1000
		for _, cid in ipairs(j.rats) do
			local m = Monster(cid)
			if m then
				gnaw(j, m)
			end
		end
	end
end

local function journeyTick()
	local j = LIVE.journey
	if not j then
		return
	end
	if #crewPlayers(j) == 0 then
		endJourney("failure", "crew gone")
		return
	end
	if j.phase == "prep" then
		if nowMs() >= j.deadline then
			startRun(j)
		end
		return
	end
	batTick(j)
	coreTick(j)
	flameTick(j)
	ratTick(j)
	if j.hp <= 0 then
		endJourney("failure", "ship destroyed")
	elseif nowMs() >= j.deadline then
		endJourney("success", "time")
	end
end

-- -----------------------------------------------------------------------------------------
-- Tick
-- -----------------------------------------------------------------------------------------
local function tick(gen)
	if gen ~= LIVE.gen or not EventsScheduler.isActive(ID) then
		return
	end
	local ok, err = pcall(function()
		journeyTick()
		LIVE.tickN = (LIVE.tickN or 0) + 1
		if LIVE.tickN % 10 == 0 then
			raidTick()
		end
	end)
	if not ok then
		logger.warn("[Annual Events] {}", string.format("pirates_death: tick failed: %s", tostring(err)))
	end
	addEvent(tick, TICK_MS, gen)
end

local function startTick()
	LIVE.gen = LIVE.gen + 1
	addEvent(tick, TICK_MS, LIVE.gen)
end

-- -----------------------------------------------------------------------------------------
-- Smaralda (npc/smaralda.lua calls these)
-- -----------------------------------------------------------------------------------------
local function refused(player)
	return staysOut(player) or not EventsScheduler.isActive(ID)
end

function PD.smaraldaSoulSeeing(npc, player)
	if refused(player) then
		return "The spirits are silent today.", false
	end
	local m = getMark(player)
	if m then
		return "You are marked by the " .. m .. ".", false
	end
	return "Even if I reveal to you the spirit mark that I see on you, there will be another task before you can join the captain's crew. ... Do you wish to know what kind of spirit is attached to your soul for this cycle?", true
end

function PD.smaraldaReveal(npc, player)
	if refused(player) then
		return "The spirits are silent today."
	end
	local m = getMark(player)
	if not m then
		m = MARKS[math.random(#MARKS)]
		setMark(player, m)
		log("%s is marked by the %s", player:getName(), m)
	end
	return MARK_TEXT[m]
end

function PD.smaraldaJoin(npc, player)
	if refused(player) then
		return "The captain is not looking for a crew right now.", false
	end
	local bagGiven = pkv(player):get("bag") == currentOcc()
	if not bagGiven then
		return "To join the crew of the captain on a journey you will have to prove you are worthy. ... You will have to catch some of the spectral scum for me. Are you willing to do that?", true
	end
	local n = getScum(player)
	if n < SCUM_NEEDED then
		log("%s asked to join with %d/%d scum", player:getName(), n, SCUM_NEEDED)
		return string.format("You have caught %d of the spectral scum. Come back when you have caught %d of them.", n, SCUM_NEEDED), false
	end
	pkv(player):set("joined", currentOcc())
	log("%s joined the crew (%d scum, mark %s)", player:getName(), n, tostring(getMark(player)))
	return "Now that you have captured enough of the spectral scum you may use my crystal ball to meet the captain. ... But keep in mind that you need three others with the same soul mark to proceed.", false
end

function PD.smaraldaGiveBag(npc, player)
	if refused(player) then
		return "The captain is not looking for a crew right now."
	end
	pkv(player):set("bag", currentOcc())
	player:addItem(SCUM_BAG, 1)
	log("%s got a scum bag", player:getName())
	return "A wise decision. Take this scum bag and catch some of the spectral scum that haunts certain towns. ... If you have caught five of them AND know your spirit mark, you may use my crystal ball to reach the old pirate captain in the netherworld."
end

function PD.smaraldaJourneys()
	return string.format("This world was successful in %d journeys. %d journeys are necessary to give the captain some peace for this month.", getWorld().journeys, JOURNEYS_TO_BLESS)
end

function PD.canTrade(player)
	return not refused(player)
end

PD.SCUM_BAG, PD.SCUM_BAG_PRICE = SCUM_BAG, SCUM_BAG_PRICE

-- -----------------------------------------------------------------------------------------
-- Items and the map's event objects
-- -----------------------------------------------------------------------------------------
local bag = Action()
function bag.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local m = target and target.isCreature and target:isCreature() and target:getMonster() or nil
	if not m or m:getName():lower() ~= "spectral scum" then
		return false
	end
	if not EventsScheduler.isActive(ID) then
		player:sendCancelMessage("Nothing happens.")
		return true
	end
	local pos = m:getPosition()
	pos:sendMagicEffect(CONST_ME_ENERGYHIT)
	m:say(MSG.zz, TALKTYPE_MONSTER_SAY)
	m:remove()
	local n = getScum(player)
	if n < SCUM_NEEDED then
		n = n + 1
		setScum(player, n)
		if n >= SCUM_NEEDED then
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.enough)
		end
	end
	log("%s caught a spectral scum at %s (%d/%d)", player:getName(), fmtPos(pos), n, SCUM_NEEDED)
	return true
end
bag:id(SCUM_BAG)
bag:register()

local ball = Action()
function ball.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if refused(player) then
		player:sendCancelMessage("The crystal ball stays dark.")
		return true
	end
	local m, n = getMark(player), getScum(player)
	if not m or n < SCUM_NEEDED or not joined(player) then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The crystal ball stays dark. Smaralda has to reveal your soul mark, and you need to catch five of the spectral scum and tell her you want to join.")
		log("%s used the crystal ball: refused (mark %s, scum %d, joined %s)", player:getName(), tostring(m), n, tostring(joined(player)))
		return true
	end
	player:teleportTo(POS.caveArrive)
	POS.caveArrive:sendMagicEffect(CONST_ME_TELEPORT)
	log("%s used the crystal ball: to the Ghost Captain (mark %s)", player:getName(), m)
	return true
end
ball:aid(AID.ball)
ball:register()

local function switchStep(on)
	return function(creature, item, position, fromPosition)
		if creature:isPlayer() and item:getId() == (on and SWITCH_OFF or SWITCH_ON) then
			item:transform(on and SWITCH_ON or SWITCH_OFF)
		end
		return true
	end
end

local tentSwitch = MoveEvent()
function tentSwitch.onStepIn(creature, item, position, fromPosition)
	switchStep(true)(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if player and not staysOut(player) and EventsScheduler.isActive(ID) then
		local m = getMark(player)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, m and ("You are marked by the " .. m:upper() .. ".") or "Smaralda has not looked into your soul yet.")
	end
	return true
end
tentSwitch:type("stepin")
tentSwitch:aid(AID.tentSwitch)
tentSwitch:register()

local tentSwitchOut = MoveEvent()
tentSwitchOut.onStepOut = switchStep(false)
tentSwitchOut:type("stepout")
tentSwitchOut:aid(AID.tentSwitch)
tentSwitchOut:register()

local caveSwitch = MoveEvent()
caveSwitch.onStepIn = switchStep(true)
caveSwitch:type("stepin")
caveSwitch:aid(AID.caveSwitch)
caveSwitch:register()

local caveSwitchOut = MoveEvent()
caveSwitchOut.onStepOut = switchStep(false)
caveSwitchOut:type("stepout")
caveSwitchOut:aid(AID.caveSwitch)
caveSwitchOut:register()

-- the crew on the switches: { players } or nil, why
function PD.crewOnSwitches(puller)
	local players, missing = {}, 0
	for _, p in ipairs(CAVE_SWITCHES) do
		local pl = topPlayer(p)
		if pl then
			players[#players + 1] = pl
		else
			missing = missing + 1
		end
	end
	local need = LIVE.crew or CREW_OFFICIAL
	if #players < need then
		return nil, string.format("%d of %d on the switches", #players, need), "Four of you have to stand on the plates when one of you pulls the lever."
	end
	local mark
	for _, pl in ipairs(players) do
		if staysOut(pl) then
			return nil, pl:getName() .. " stays out", "The mechanism does not move."
		end
		local m = getMark(pl)
		if not m then
			return nil, pl:getName() .. " has no mark", pl:getName() .. " does not know the soul mark yet."
		end
		if mark and m ~= mark then
			return nil, "marks differ", "All of you have to be aligned to the same spirit mark."
		end
		mark = m
		if getScum(pl) < SCUM_NEEDED or not joined(pl) then
			return nil, pl:getName() .. " has " .. getScum(pl) .. " scum", pl:getName() .. " has not proven worthy yet: five spectral scum and Smaralda's word are needed."
		end
	end
	return players, mark
end

local lever = Action()
function lever.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if item:getId() == LEVER_OFF then
		item:transform(LEVER_ON)
	else
		item:transform(LEVER_OFF)
	end
	if refused(player) then
		return true
	end
	if LIVE.journey then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The ship is already at sea. Wait until it returns.")
		log("%s pulled the lever: the ship is at sea (journey %d)", player:getName(), LIVE.journey.n)
		return true
	end
	local players, why, text = PD.crewOnSwitches(player)
	if not players then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text or why)
		log("%s pulled the lever: refused (%s)", player:getName(), why)
		return true
	end
	for _, pl in ipairs(players) do
		setScum(pl, getScum(pl) - SCUM_NEEDED)
	end
	PD.startJourney(players, "lever " .. player:getName() .. " mark " .. why)
	return true
end
lever:aid(AID.lever)
lever:register()

local exit = MoveEvent()
function exit.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if player then
		player:teleportTo(POS.exitTo)
		POS.exitTo:sendMagicEffect(CONST_ME_TELEPORT)
		log("%s left the cave", player:getName())
	end
	return true
end
exit:type("stepin")
exit:aid(AID.exit)
exit:register()

local telescope = Action()
function telescope.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local j = LIVE.journey
	local pos = item:getPosition()
	local lane
	for i, x in ipairs(LANES) do
		if x == pos.x then
			lane = i
		end
	end
	local b = j and lane and j.bats[lane]
	if not b then
		player:sendTextMessage(MESSAGE_STATUS, "You see nothing but the mists of the netherworld.")
		return true
	end
	removeItem(P(LANES[lane], b.y, SKY.z), BAT)
	P(LANES[lane], b.y, SKY.z):sendMagicEffect(CONST_ME_POFF)
	j.bats[lane] = nil
	j.batsShot = (j.batsShot or 0) + 1
	log("journey %d: %s shot the bat in lane %d", j.n, player:getName(), lane)
	return true
end
telescope:aid(AID.telescope)
telescope:register()

-- "fire energy", "earth energy", but plain "energy"
local function elemWords(elem)
	return elem == "energy" and "energy" or (elem .. " energy")
end

local function setCharge(player, elem)
	local j = LIVE.journey
	if not j then
		return
	end
	j.charges[player:getId()] = { elem = elem, untilMs = nowMs() + CHARGE_S * 1000 }
	player:removeCondition(CONDITION_OUTFIT)
	local c = Condition(CONDITION_OUTFIT)
	c:setTicks(CHARGE_S * 1000)
	c:setOutfit({ lookType = ELEM[elem].look })
	player:addCondition(c)
	player:getPosition():sendMagicEffect(ELEM[elem].effect)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "You are charged with " .. elemWords(elem) .. "! Bring it to the " .. elem .. " shrine.")
end

local charge = MoveEvent()
function charge.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	local j = LIVE.journey
	if not player or not j or j.phase ~= "run" or j.flameOutUntil then
		return true
	end
	local elem = ELEMS[math.random(#ELEMS)]
	setCharge(player, elem)
	log("journey %d: %s charged with %s", j.n, player:getName(), elem)
	return true
end
charge:type("stepin")
charge:aid(AID.charge)
charge:register()

local shrine = Action()
function shrine.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local j = LIVE.journey
	local c = j and j.charges[player:getId()]
	local elem
	for _, s in ipairs(SHRINES) do
		if s.id == item:getId() then
			elem = s.elem
		end
	end
	if not c then
		player:sendTextMessage(MESSAGE_STATUS, "You carry no elemental energy.")
		return true
	end
	clearCharge(player)
	if c.elem ~= elem then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The " .. tostring(elem) .. " shrine does not accept " .. elemWords(c.elem) .. ". Your charge is lost.")
		log("journey %d: %s used the %s shrine with %s: wrong", j.n, player:getName(), tostring(elem), c.elem)
		return true
	end
	item:getPosition():sendMagicEffect(ELEM[elem].effect)
	if j.flameOutUntil then
		j.flameOutUntil = nil
		setFlame(true)
	end
	j.flameUntil = nowMs() + FLAME_BURN_S * 1000
	j.fed = (j.fed or 0) + 1
	POS.flame:sendMagicEffect(CONST_ME_PURPLEENERGY)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The purple flame burns bright again!")
	log("journey %d: %s fed the flame at the %s shrine (%d)", j.n, player:getName(), elem, j.fed)
	return true
end
shrine:aid(AID.shrine)
shrine:register()

local vortex = MoveEvent()
function vortex.onStepIn(creature, item, position, fromPosition)
	local m = creature:getMonster()
	if m and m:getName():lower() == "sloth wraith" then
		position:sendMagicEffect(CONST_ME_POFF)
		m:remove()
		if LIVE.journey then
			log("journey %d: a sloth wraith vanished in a vortex", LIVE.journey.n)
		end
		return true
	end
	local player = creature:getPlayer()
	local j = LIVE.journey
	if player and j and j.charges[player:getId()] then
		clearCharge(player)
		position:sendMagicEffect(CONST_ME_POFF)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The spectral vortex discharged your elemental energy!")
		log("journey %d: %s discharged by a vortex", j.n, player:getName())
	end
	return true
end
vortex:type("stepin")
vortex:aid(AID.vortex)
vortex:register()

local grate = MoveEvent()
function grate.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	local j = LIVE.journey
	if player and j and j.charges[player:getId()] then
		clearCharge(player)
		local d = Condition(CONDITION_DRUNK)
		d:setTicks(GRATE_DRUNK_MS)
		player:addCondition(d)
		position:sendMagicEffect(CONST_ME_ENERGYHIT)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "The iron grate discharged your elemental energy and confused you!")
		log("journey %d: %s discharged by a grate", j.n, player:getName())
	end
	return true
end
grate:type("stepin")
grate:aid(AID.grate)
grate:register()

local duster = Action()
function duster.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local m = target and target.isCreature and target:isCreature() and target:getMonster() or nil
	if not m or m:getName():lower() ~= "ghost rat" then
		return false
	end
	m:getPosition():sendMagicEffect(CONST_ME_POFF)
	m:remove()
	local j = LIVE.journey
	if j then
		j.ratsKilled = (j.ratsKilled or 0) + 1
		log("journey %d: %s dusted a ghost rat (%d)", j.n, player:getName(), j.ratsKilled)
	end
	return true
end
duster:id(DUSTER)
duster:register()

local kit = Action()
function kit.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local tile = toPosition and Tile(toPosition)
	if not tile then
		return false
	end
	local j = LIVE.journey
	for _, id in ipairs({ CRACK2, CRACK1 }) do
		if tile:getItemById(id) then
			removeItem(toPosition, id)
			toPosition:sendMagicEffect(CONST_ME_BLOCKHIT)
			if j then
				j.holes[key(toPosition)] = nil
				j.mended = (j.mended or 0) + 1
				log("journey %d: %s mended the floor at %s (%d)", j.n, player:getName(), fmtPos(toPosition), j.mended)
			end
			return true
		end
	end
	local g = tile:getGround()
	if g and g:getId() == LEAK then
		player:sendTextMessage(MESSAGE_STATUS, "The water is already leaking in. This hole cannot be mended any more.")
		return true
	end
	return false
end
kit:id(KIT)
kit:register()

-- -----------------------------------------------------------------------------------------
-- World reward: +10 % experience from the 23 undead creatures
-- -----------------------------------------------------------------------------------------
local undeadExp = EventCallback("PiratesDeathUndeadExp")
function undeadExp.playerOnGainExperience(player, target, gained, rawExp)
	if not target then
		return gained
	end
	local monster = target:getMonster()
	if not monster then
		return gained
	end
	return PD.undeadExpFor(monster:getName(), gained)
end
undeadExp:register()

-- -----------------------------------------------------------------------------------------
-- Login on the ship / in the cave
-- -----------------------------------------------------------------------------------------
local login = CreatureEvent("PiratesDeathLogin")
function login.onLogin(player)
	local pos = player:getPosition()
	local onShip = inBox(pos, SHIP_BOX)
	local inCave = inBox(pos, CAVE_BOX)
	if onShip or (inCave and not EventsScheduler.isActive(ID)) then
		local j = LIVE.journey
		if onShip and j and j.crew[player:getId()] then
			return true
		end
		local to = EventsScheduler.isActive(ID) and POS.caveArrive or POS.exitTo
		player:teleportTo(to)
		log("%s logged in at %s: moved to %s", player:getName(), fmtPos(pos), fmtPos(to))
	end
	return true
end
login:register()

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
-- Game.loadMap runs on the dispatcher: the map may be read a few seconds after the boot evaluation
local function scanSoon(tries)
	if not EventsScheduler.isActive(ID) then
		return
	end
	if scanMap() then
		placeNpcs()
		return
	end
	if tries <= 0 then
		return
	end
	addEvent(scanSoon, 3000, tries - 1)
end

local function materialise()
	scanSoon(10)
	placeNpcs()
end

local function teardown(why)
	LIVE.gen = LIVE.gen + 1
	local j = LIVE.journey
	if j then
		endJourney("failure", why)
	end
	clearShip(nil)
	removeNpcs()
	local scum = clearScum()
	local n = 0
	for _, p in ipairs(Game.getPlayers()) do
		local pos = p:getPosition()
		if inBox(pos, SHIP_BOX) or inBox(pos, CAVE_BOX) then
			sendOut(p, POS.exitTo, "closed")
			n = n + 1
		end
	end
	log("closed (%s): Smaralda, the Ghost Captains and %d scum removed, %d player(s) brought back to the lighthouse", why, scum, n)
end

AnnualEvents.register(ID, {
	-- the event map: loaded at a server start on a day the event is on, never removed (AnnualEvents overlay)
	overlay = {
		area = "pirates_death",
		map = DIR .. "pirates_death.otbm",
	},
	onStart = function(ctx)
		local w = getWorld()
		local fresh = freshWorld(ctx.occ)
		if w.blessed and (tonumber(w.rewardUntil) or 0) > now() then
			fresh.prevRewardUntil = w.rewardUntil
		end
		setWorld(fresh)
		log("started occurrence %s, ends %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs), AnnualEvents.formatTime(ctx.rewardUntil))
	end,
	onActive = function(ctx)
		local w = runningWorld()
		materialise()
		startTick()
		raidTick()
		log("active (%s): %d/%d journeys, ship %s, Smaralda %s, captain %s, crew %d", ctx.boot and "boot" or tostring(ctx.reason), w.journeys, JOURNEYS_TO_BLESS, LIVE.built and "map read" or "map not loaded", npcUp("smaralda") and "up" or "missing", npcUp("captain") and "up" or "missing", LIVE.crew or CREW_OFFICIAL)
	end,
	onInactive = function()
		teardown("inactive")
	end,
	onEnd = function(ctx)
		local w = getWorld()
		teardown("end")
		log("ended: %d/%d journeys: %s", w.journeys, JOURNEYS_TO_BLESS, w.blessed and ("the world is blessed until " .. AnnualEvents.formatTime(w.rewardUntil)) or "no blessing")
	end,
})

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.pirates_death = {
	LIVE = LIVE,
	runningWorld = runningWorld,
	getMark = getMark,
	getScum = getScum,
	joined = joined,
	lifetimeJourneys = lifetimeJourneys,
	fmtPos = fmtPos,
	JOURNEYS_TO_BLESS = JOURNEYS_TO_BLESS,
	scumAlive = scumAlive,
	npcUp = npcUp,
	CREW_OFFICIAL = CREW_OFFICIAL,
	aliveList = aliveList,
	SHRINES = SHRINES,
	P = P,
	TENT = TENT,
	POS = POS,
	-- rebuilt when the map is read
	scanned = function()
		return { CAVE_SWITCHES = CAVE_SWITCHES, EXIT_POS = EXIT_POS, VORTICES = VORTICES, GRATES = GRATES, DECK_TILES = DECK_TILES }
	end,
	raid = raid,
	MARK_TEXT = MARK_TEXT,
	setMark = setMark,
	setScum = setScum,
	SCUM_NEEDED = SCUM_NEEDED,
	pkv = pkv,
	currentOcc = currentOcc,
	startRun = startRun,
	setWorld = setWorld,
	bless = bless,
	LANES = LANES,
	SKY = SKY,
	nowMs = nowMs,
	placeItem = placeItem,
	BAT = BAT,
	ELEM = ELEM,
	setCharge = setCharge,
	CRACK1 = CRACK1,
	CRACK2 = CRACK2,
	key = key,
	endJourney = endJourney,
	freshWorld = freshWorld,
	SCUM_BAG = SCUM_BAG,
	DUSTER = DUSTER,
	KIT = KIT,
	PIRATE_BAG = PIRATE_BAG,
	SURPRISE = SURPRISE,
}
