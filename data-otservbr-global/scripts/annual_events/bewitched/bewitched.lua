--[[
	Bewitched (June 21 -> 25, rewards for 10 days)

	Official behaviour (Bewitched, the official Bewitched quest details, "Bewitched/Statistics", "Minzy",
	"Bane Bringer", "Bane Lord", the achievement pages):
	  * The witches' cauldron under the Green Claw Swamp (Canary's map has it: 32730-32732 / 31932-31935,
	    z12). A new phase every 8 hours from the start; each phase needs 200 of one ingredient (the first
	    is always Lump of Dirt, then random, repeats allowed), shown on the altars left and right of the
	    cauldron. Only that item is accepted, and only until 200 are in.
	  * Contribute: use the cauldron's lower right edge on the ingredient (12302, the only multiuse part).
	    Dry pieces of wood go down the chute (1 favour, no effect on the quest; works out of the event too).
	  * A phase that ends short fails the event: no more phases, login message "The curse of the
	    bane-bringer has come over Tibia. Prepare for dire times!".
	  * Bane Bringers (20-35) raid the room under the cauldron at every phase start but the first, and
	    on a 25-minute raid tick: 30 raids in 232 ticks (12.9 %); 16 of those 30 brought the Bane Lord.
	    Unkilled raiders vanish after 10 minutes.
	  * Favour per ingredient (1 wood, 5 / 10 / 15 by ingredient) is traded with Minzy for potions or, once
	    a year per character, a raven kit for 1000. Unspent favour carries over.
	  * Success: 50 % more experience for 10 days.
	  * Achievements: Witches Lil' Helper (1 ingredient), Banebringers' Bane (50), Honorary Witch (500),
	    Fire Lighter (1 wood), Fire Devil (100), Pyromaniac (500), Bewitcher (750 favour), I Did My Part.

	Not on Canary's map: the Witch's Clocks (time to the next phase); Minzy's `status` answers instead.
	Own wording (no source): the cauldron / chute / refusal messages, the success broadcast, `status`.

	State
	  player KV `bewitched`/`me` = { favour, ingredients, wood, ravenYear }
	  world  KV `bewitched`/`world` = { occ, phase, ing, got, result (0 running, 1 WON, 2 LOST), rewardUntil }

	GM: /event info|start|stop bewitched; test actions `/event <action> bewitched [args]`: next | got <n> |
	    ing <itemId> | raid [lord] | clearraid | favour <n> | reset | result <0|1|2> | xptest
]]

local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "bewitched"

local PHASE_SECS = 8 * 3600
local NEED = 200
local FIRST = 9692 -- lump of dirt
local RAID_EVERY = 25 * 60
local RAID_PERMILLE = 129 -- 30 / 232 ticks
local LORD_PCT = 53 -- 16 / 30 raids
local RAID_MIN, RAID_MAX = 20, 35
local RAID_LIFE = 10 * 60
local XP_PCT = 50
local TICK_MS = 30000
local RAVEN_COST = 1000

local INGREDIENTS = {
	[9692] = 5, -- lump of dirt
	[11539] = 5, -- goblin ear
	[8031] = 5, -- spider fangs
	[5894] = 10, -- bat wing
	[10301] = 10, -- centipede leg
	[9651] = 10, -- scorpion tail
	[17461] = 10, -- marsh stalker beak
	[11472] = 15, -- minotaur horn
	[10281] = 15, -- tarantula egg
	[10315] = 15, -- sulphurous stone
	[18925] = 15, -- lancet
	[11512] = 15, -- small flask of eyedrops
}
local ING_LIST = {}
for id in pairs(INGREDIENTS) do
	ING_LIST[#ING_LIST + 1] = id
end
table.sort(ING_LIST)

local WOOD, WOOD_FAVOUR = 11982, 1
local EDGE = 12302
local CHUTE = { [12301] = true, [12302] = true }
local CAULDRON_POS = { x = 32731, y = 31934, z = 12 }
local ALTARS = { { x = 32729, y = 31932, z = 12 }, { x = 32733, y = 31932, z = 12 } }
local DISPLAY_AID = 46871
local RAID_BOX = { x1 = 32716, y1 = 31936, x2 = 32750, y2 = 31967, z = 13 }

local POTIONS = {
	{ id = 268, name = "mana potion", cost = 5 },
	{ id = 237, name = "strong mana potion", cost = 8 },
	{ id = 238, name = "great mana potion", cost = 12 },
	{ id = 23373, name = "ultimate mana potion", cost = 37 },
	{ id = 266, name = "health potion", cost = 5 },
	{ id = 236, name = "strong health potion", cost = 10 },
	{ id = 239, name = "great health potion", cost = 19 },
	{ id = 7643, name = "ultimate health potion", cost = 31 },
	{ id = 23375, name = "supreme health potion", cost = 51 },
	{ id = 7642, name = "great spirit potion", cost = 19 },
	{ id = 23374, name = "ultimate spirit potion", cost = 35 },
}
-- longest name first, so "great mana potion" is not read as "mana potion"
local POTIONS_BY_LEN = {}
for _, p in ipairs(POTIONS) do
	POTIONS_BY_LEN[#POTIONS_BY_LEN + 1] = p
end
table.sort(POTIONS_BY_LEN, function(a, b)
	return #a.name > #b.name
end)
local RAVENS = { black = 30371, grey = 30372, white = 30373 }

local MSG = {
	begun = "The witches of the green claw swamp need your help to protect the world from the bane-bringers.",
	phase = "The swamp witches need new reagents for their brew!",
	curse = "The curse of the bane-bringer has come over Tibia. Prepare for dire times!",
	-- own wording (no source)
	won = "The witches' brew is complete and the bane-bringers' curse has been averted! Everyone gains 50% more experience for 10 days.",
	notNow = "The witches do not need any ingredients right now.",
	failed = "The ritual has failed. The cauldron does not accept anything anymore.",
	wrong = "Only %s are needed for the brew right now.",
	full = "The cauldron has enough %s for now.",
	gave = "You add %d %s to the brew and gain %d favour. The cauldron holds %d of %d.",
	enough = "The cauldron has all the %s it needs for this phase.",
	wood = "You throw the dry piece of wood down the chute and the fire under the cauldron flares up. You gain %d favour.",
	notIng = "Use the cauldron on an ingredient.",
}

BEWITCHED_STATS = BEWITCHED_STATS or { ingredients = 0, wood = 0, raids = 0, lords = 0 }
local STATS = BEWITCHED_STATS

local function log(fmt, ...)
	eventLog("bewitched: " .. fmt, ...)
end

local function inBox(pos, b)
	return pos and pos.z == b.z and pos.x >= b.x1 and pos.x <= b.x2 and pos.y >= b.y1 and pos.y <= b.y2
end

local function plural(id)
	local it = ItemType(id)
	local p = it:getPluralName()
	return (p and p ~= "") and p or it:getName()
end

-- -----------------------------------------------------------------------------------------
-- World and player state
-- -----------------------------------------------------------------------------------------
local function currentOcc()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

local function freshWorld(occ)
	return { occ = occ, phase = 1, ing = FIRST, got = 0, result = 0, rewardUntil = 0 }
end

local function getWorld()
	local w = kv.scoped(ID):get("world")
	if type(w) ~= "table" then
		w = freshWorld(0)
	end
	w.phase = tonumber(w.phase) or 1
	w.ing = tonumber(w.ing) or FIRST
	w.got = tonumber(w.got) or 0
	w.result = tonumber(w.result) or 0
	return w
end

local function setWorld(w)
	kv.scoped(ID):set("world", w)
end

local function runningWorld()
	local w = getWorld()
	local occ = currentOcc()
	if occ ~= 0 and w.occ ~= occ then
		w = freshWorld(occ)
		setWorld(w)
	end
	return w
end

local function rewardActive(now)
	local w = getWorld()
	return w.result == 1 and (now or os.time()) < (tonumber(w.rewardUntil) or 0) and not EventsScheduler.isActive(ID), w
end

local function meOf(player)
	local r = player:kv():scoped(ID):get("me")
	if type(r) ~= "table" then
		r = {}
	end
	r.favour = tonumber(r.favour) or 0
	r.ingredients = tonumber(r.ingredients) or 0
	r.wood = tonumber(r.wood) or 0
	r.ravenYear = tonumber(r.ravenYear) or 0
	return r
end

local function saveMe(player, r)
	player:kv():scoped(ID):set("me", r)
end

local function award(player, name)
	if not player:hasAchievement(name) then
		player:addAchievement(name)
	end
end

local function gainFavour(player, r, n)
	r.favour = r.favour + n
	if r.favour >= 750 then
		award(player, "Bewitcher")
	end
end

-- -----------------------------------------------------------------------------------------
-- Altars (the ingredient of the phase on display)
-- -----------------------------------------------------------------------------------------
local function clearAltars()
	for _, p in ipairs(ALTARS) do
		local tile = Tile(Position(p))
		if tile then
			for _, it in ipairs(tile:getItems() or {}) do
				if it:getActionId() == DISPLAY_AID then
					it:remove()
				end
			end
		end
	end
end

local function showAltars(ing)
	clearAltars()
	if not ing then
		return
	end
	for _, p in ipairs(ALTARS) do
		local it = Game.createItem(ing, 1, Position(p))
		if it then
			it:setActionId(DISPLAY_AID)
		end
	end
end

local noMove = EventCallback("AnnualBewitchedAltarNoMove")
function noMove.playerOnMoveItem(player, item, count, fromPosition, toPosition, fromCylinder, toCylinder)
	if item:getActionId() == DISPLAY_AID and INGREDIENTS[item:getId()] then
		player:sendCancelMessage(RETURNVALUE_NOTMOVABLE)
		return false
	end
	return true
end
noMove:register()

-- -----------------------------------------------------------------------------------------
-- Bane Bringer raids
-- -----------------------------------------------------------------------------------------
local raid = BEWITCHED_RAID or { ids = {}, gen = 0, nextTick = 0 }
BEWITCHED_RAID = raid

local function aliveRaid()
	local alive = {}
	for _, cid in ipairs(raid.ids) do
		if Monster(cid) then
			alive[#alive + 1] = cid
		end
	end
	raid.ids = alive
	return #alive
end

local function clearRaid()
	for _, cid in ipairs(raid.ids) do
		local m = Monster(cid)
		if m then
			m:getPosition():sendMagicEffect(CONST_ME_POFF)
			m:remove()
		end
	end
	raid.ids = {}
end

local function freeTile(pos)
	local tile = Tile(pos)
	return tile and tile:getGround() and not tile:hasFlag(TILESTATE_BLOCKSOLID) and not tile:hasFlag(TILESTATE_PROTECTIONZONE) and not tile:hasFlag(TILESTATE_FLOORCHANGE) and tile:getCreatureCount() == 0
end

local function spawnRaid(withLord, why)
	aliveRaid()
	local want = math.random(RAID_MIN, RAID_MAX)
	local made, lord = 0, false
	local tries = 0
	local function place(name)
		while tries < want * 12 do
			tries = tries + 1
			local pos = Position(math.random(RAID_BOX.x1, RAID_BOX.x2), math.random(RAID_BOX.y1, RAID_BOX.y2), RAID_BOX.z)
			if freeTile(pos) then
				local m = Game.createMonster(name, pos, false, false)
				if m then
					raid.ids[#raid.ids + 1] = m:getId()
					pos:sendMagicEffect(CONST_ME_TELEPORT)
					return true
				end
			end
		end
		return false
	end
	if withLord then
		lord = place("Bane Lord")
	end
	for _ = 1, want do
		if place("Bane Bringer") then
			made = made + 1
		end
	end
	STATS.raids = STATS.raids + 1
	if lord then
		STATS.lords = STATS.lords + 1
	end
	local ids = {}
	for i = #raid.ids - made - (lord and 1 or 0) + 1, #raid.ids do
		local cid = raid.ids[i]
		ids[#ids + 1] = cid
	end
	addEvent(function()
		for _, cid in ipairs(ids) do
			local m = Monster(cid)
			if m then
				m:getPosition():sendMagicEffect(CONST_ME_POFF)
				m:remove()
			end
		end
	end, RAID_LIFE * 1000)
	log("raid (%s): %d of %d bane bringers%s, vanish in %d s", why, made, want, lord and " + the Bane Lord" or "", RAID_LIFE)
	return made, lord
end

-- -----------------------------------------------------------------------------------------
-- Phases
-- -----------------------------------------------------------------------------------------
local function phaseAt(now)
	local win = AnnualEvents.window(ID)
	if not win or not win.startTs or win.startTs == 0 then
		return 1
	end
	-- the event is still on in its very last second: that belongs to the last phase
	now = math.min(now, win.endTs - 1)
	return math.max(1, math.floor((now - win.startTs) / PHASE_SECS) + 1)
end

local function fail(w, why)
	w.result = 2
	setWorld(w)
	clearAltars()
	clearRaid()
	Game.broadcastMessage(MSG.curse, MESSAGE_EVENT_ADVANCE)
	log("FAILED in phase %d (%s): %d of %d %s", w.phase, why, w.got, NEED, plural(w.ing))
end

-- the phase boundary: the old phase must be full, then a new ingredient, the broadcast and a raid
local function nextPhase(w, toPhase, why)
	if w.got < NEED then
		fail(w, why)
		return false
	end
	w.phase = toPhase
	w.ing = ING_LIST[math.random(#ING_LIST)]
	w.got = 0
	setWorld(w)
	showAltars(w.ing)
	Game.broadcastMessage(MSG.phase, MESSAGE_EVENT_ADVANCE)
	log("phase %d (%s): %d %s needed", w.phase, why, NEED, plural(w.ing))
	spawnRaid(false, "phase " .. w.phase)
	return true
end

local function tick()
	if not EventsScheduler.isActive(ID) then
		return
	end
	local w = runningWorld()
	if w.result ~= 0 then
		return
	end
	local now = os.time()
	local cur = phaseAt(now)
	if w.phase < cur then
		AnnualEvents.beforeCount(ID)
		nextPhase(runningWorld(), cur, "8 h")
		w = getWorld()
		if w.result ~= 0 then
			return
		end
	end
	if raid.nextTick > 0 and now >= raid.nextTick then
		raid.nextTick = raid.nextTick + RAID_EVERY
		if math.random(1000) <= RAID_PERMILLE then
			spawnRaid(math.random(100) <= LORD_PCT, "25 min tick")
		end
	end
end

local function startTick()
	raid.gen = raid.gen + 1
	local gen = raid.gen
	local function loop()
		if gen ~= raid.gen or not EventsScheduler.isActive(ID) then
			return
		end
		tick()
		addEvent(loop, TICK_MS)
	end
	addEvent(loop, TICK_MS)
end

-- -----------------------------------------------------------------------------------------
-- The cauldron: ingredients (edge on the ingredient) and wood (wood on the chute)
-- -----------------------------------------------------------------------------------------
Bewitched = Bewitched or {}

local function refuse(player, text)
	player:sendTextMessage(MESSAGE_FAILURE, text)
	log("%s refused: %s", player:getName(), text)
	return true
end

-- start and end of the phase the cauldron is in, nil when nothing is brewed
function Bewitched.phaseWindow()
	local win = AnnualEvents.window(ID)
	if not win then
		return nil
	end
	local w = getWorld()
	if w.occ ~= win.occ then
		w = freshWorld(win.occ)
	end
	if w.result ~= 0 then
		return nil
	end
	local from = win.startTs + (w.phase - 1) * PHASE_SECS
	return from, math.min(from + PHASE_SECS, win.endTs)
end

-- up to n pieces of the wanted ingredient into the cauldron: returns how many it took
function Bewitched.addIngredients(n)
	local w = runningWorld()
	n = math.min(n, NEED - w.got)
	if w.result == 2 or n <= 0 then
		return 0
	end
	w.got = w.got + n
	setWorld(w)
	STATS.ingredients = STATS.ingredients + n
	Position(CAULDRON_POS):sendMagicEffect(CONST_ME_MAGIC_GREEN)
	if w.got >= NEED then
		for _, p in ipairs(Game.getSpectators(Position(CAULDRON_POS), false, true, 9, 9, 7, 7)) do
			p:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format(MSG.enough, plural(w.ing)))
		end
		log("phase %d complete", w.phase)
	end
	return n
end

function Bewitched.contribute(player, target)
	if type(target) ~= "userdata" or not target.isItem or not target:isItem() or target:getActionId() == DISPLAY_AID then
		return refuse(player, MSG.notIng)
	end
	if not EventsScheduler.isActive(ID) then
		return refuse(player, MSG.notNow)
	end
	local w = runningWorld()
	if w.result == 2 then
		return refuse(player, MSG.failed)
	end
	local id = target:getId()
	if id ~= w.ing then
		return refuse(player, string.format(MSG.wrong, plural(w.ing)))
	end
	local left = NEED - w.got
	if left <= 0 then
		return refuse(player, string.format(MSG.full, plural(w.ing)))
	end
	local n = math.min(math.max(target:getCount(), 1), left)
	if not target:remove(n) then
		return true
	end
	local r = meOf(player)
	local fav = n * INGREDIENTS[id]
	gainFavour(player, r, fav)
	r.ingredients = r.ingredients + n
	saveMe(player, r)
	award(player, "Witches Lil' Helper")
	award(player, "I Did My Part")
	if r.ingredients >= 50 then
		award(player, "Banebringers' Bane")
	end
	if r.ingredients >= 500 then
		award(player, "Honorary Witch")
	end
	local what = n == 1 and ItemType(id):getName() or plural(id)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format(MSG.gave, n, what, fav, w.got + n, NEED))
	log("%s added %d %s (+%d favour, now %d): %d/%d", player:getName(), n, what, fav, r.favour, w.got + n, NEED)
	Bewitched.addIngredients(n)
	return true
end

local edge = Action()
function edge.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	return Bewitched.contribute(player, target)
end
edge:id(EDGE)
edge:register()

local wood = Action()
function wood.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if type(target) ~= "userdata" or not target.isItem or not target:isItem() or not CHUTE[target:getId()] then
		return false
	end
	if not item:remove(1) then
		return true
	end
	local r = meOf(player)
	gainFavour(player, r, WOOD_FAVOUR)
	r.wood = r.wood + 1
	saveMe(player, r)
	award(player, "Fire Lighter")
	if r.wood >= 100 then
		award(player, "Fire Devil")
	end
	if r.wood >= 500 then
		award(player, "Pyromaniac")
	end
	if EventsScheduler.isActive(ID) then
		award(player, "I Did My Part")
	end
	STATS.wood = STATS.wood + 1
	target:getPosition():sendMagicEffect(CONST_ME_HITBYFIRE)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format(MSG.wood, WOOD_FAVOUR))
	log("%s fed the fire (+%d favour, now %d, wood %d)", player:getName(), WOOD_FAVOUR, r.favour, r.wood)
	return true
end
wood:id(WOOD)
wood:register()

-- -----------------------------------------------------------------------------------------
-- Minzy (favour, potions, ravens, the brew)
-- -----------------------------------------------------------------------------------------
local pending = {}

function Bewitched.statusText()
	local w = EventsScheduler.isActive(ID) and runningWorld() or getWorld()
	if not EventsScheduler.isActive(ID) then
		return w.result == 1 and "The brew was completed." or "The ritual is not being held right now."
	end
	if w.result == 2 then
		return "The ritual has failed."
	end
	local win = AnnualEvents.window(ID)
	local endsIn = win and win.startTs and (win.startTs + w.phase * PHASE_SECS - os.time()) or 0
	return string.format("This is phase %d. The cauldron holds %d of %d %s. The phase ends in %d minutes.", w.phase, w.got, NEED, plural(w.ing), math.max(0, math.floor(endsIn / 60)))
end

function Bewitched.npcTalk(npc, player, message, npcHandler)
	local pid = player:getId()
	local msg = message:lower()
	local topic = npcHandler:getTopic(pid)
	local function say(t)
		log("minzy to %s: %s", player:getName(), (type(t) == "table" and t[1] or t):sub(1, 90))
		npcHandler:say(t, npc, player, 100)
	end

	if topic == 20 or topic == 21 then
		npcHandler:setTopic(pid, 0)
		local p = pending[pid]
		pending[pid] = nil
		if not p or not MsgContains(msg, "yes") then
			say("Then not.")
			return true
		end
		local r = meOf(player)
		if r.favour < p.cost then
			say("Sorry, your favour is not high enough.")
			return true
		end
		if topic == 21 and r.ravenYear == tonumber(os.date("%Y")) then
			say("Hello, you already received a pet recently. It will take months to refill my stock - a raven like that doesn't hatch every day - and others want one, too. So please be patient for now.")
			return true
		end
		local given = player:addItem(p.id, p.count)
		if not given then
			say("You do not have enough room.")
			return true
		end
		r.favour = r.favour - p.cost
		if topic == 21 then
			r.ravenYear = tonumber(os.date("%Y"))
		end
		saveMe(player, r)
		log("%s bought %d x %d for %d favour (%d left)", player:getName(), p.count, p.id, p.cost, r.favour)
		say("Here you are.")
		return true
	end

	if MsgContains(msg, "favour") or MsgContains(msg, "favor") then
		say({
			"By sacrificing items for our cause or igniting the cauldron's fire you will gain some favour within our circle. ...",
			"We are willing to trade certain potions to you. Your current favour is " .. meOf(player).favour .. ".",
			"There is also the option of choosing one of my trusty ravens instead, a black, grey or white one.",
		})
		return true
	end

	for colour, itemId in pairs(RAVENS) do
		if MsgContains(msg, colour) then
			local r = meOf(player)
			if r.ravenYear == tonumber(os.date("%Y")) then
				say("Hello, you already received a pet recently. It will take months to refill my stock - a raven like that doesn't hatch every day - and others want one, too. So please be patient for now.")
			elseif r.favour < RAVEN_COST then
				say("Sorry, your favour is not high enough.")
			else
				pending[pid] = { id = itemId, count = 1, cost = RAVEN_COST }
				npcHandler:setTopic(pid, 21)
				say(string.format("Do you want to buy a %s raven for %d favour?", colour, RAVEN_COST))
			end
			return true
		end
	end

	for _, p in ipairs(POTIONS_BY_LEN) do
		if msg:find(p.name, 1, true) then
			local count = math.max(1, math.min(tonumber(msg:match("^%s*(%d+)")) or 1, 100))
			pending[pid] = { id = p.id, count = count, cost = p.cost * count }
			npcHandler:setTopic(pid, 20)
			say(string.format("Do you want to buy %d %s for %d favour?", count, count == 1 and p.name or ItemType(p.id):getPluralName() ~= "" and ItemType(p.id):getPluralName() or p.name, p.cost * count))
			return true
		end
	end

	if MsgContains(msg, "potions") or MsgContains(msg, "trade") or MsgContains(msg, "offer") then
		local parts = {}
		for _, p in ipairs(POTIONS) do
			parts[#parts + 1] = string.format("{%s} for %d", p.name, p.cost)
		end
		say({ "These are my offers.", table.concat(parts, ", ") .. " favour. Tell me how many you want, like '5 mana potion'." })
		return true
	end

	if MsgContains(msg, "raven") then
		say("There is also the option of choosing one of my trusty ravens instead, a black, grey or white one.")
		return true
	end

	if MsgContains(msg, "brew") then
		local w = getWorld()
		if w.result == 1 then
			say({
				"We made it! Oh this joy. Seeing all those good people working together warms my heart. You did a great thing in averting the bane bringers' curse. ...",
				"One whole year we will enjoy fortune and luck as we know and love it. In the imminent time though be prepared for a great surge of luck!",
			})
		else
			say("The brew is not ready by far. We are just beginning and there is much left to be done.")
		end
		return true
	end

	if MsgContains(msg, "status") or MsgContains(msg, "phase") then
		say(Bewitched.statusText())
		return true
	end
	return false
end

-- -----------------------------------------------------------------------------------------
-- Reward and login
-- -----------------------------------------------------------------------------------------
local function withBonus(gained)
	if gained > 0 and rewardActive() then
		return gained + math.floor(gained * XP_PCT / 100)
	end
	return gained
end

local exp = EventCallback("AnnualBewitchedExperience")
function exp.playerOnGainExperience(player, target, gained, rawExp)
	return withBonus(gained)
end
exp:register()

local login = CreatureEvent("AnnualBewitchedLogin")
function login.onLogin(player)
	local text
	if EventsScheduler.isActive(ID) then
		text = runningWorld().result == 2 and MSG.curse or MSG.begun
	else
		local w = getWorld()
		if w.result == 2 and os.time() < (tonumber(w.rewardUntil) or 0) then
			text = MSG.curse
		end
	end
	if text then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
		if not player:isBotPlayer() then
			log("login message to %s: %s", player:getName(), text:sub(1, 60))
		end
	end
	return true
end
login:register()

-- -----------------------------------------------------------------------------------------
-- Calendar hooks
-- -----------------------------------------------------------------------------------------
local function settle(ctx)
	local w = getWorld()
	if ctx and ctx.occ and w.occ ~= ctx.occ then
		w = freshWorld(ctx.occ)
	end
	if w.result ~= 2 then
		w.result = w.got >= NEED and 1 or 2
	end
	local until_ = ctx and ctx.rewardUntil or 0
	w.rewardUntil = (until_ and until_ > os.time()) and until_ or (os.time() + 10 * 86400)
	setWorld(w)
	clearAltars()
	clearRaid()
	if w.result == 1 then
		Game.broadcastMessage(MSG.won, MESSAGE_EVENT_ADVANCE)
	else
		Game.broadcastMessage(MSG.curse, MESSAGE_EVENT_ADVANCE)
	end
	log("ended in phase %d: %d/%d %s -> %s until %s", w.phase, w.got, NEED, plural(w.ing), w.result == 1 and "WON (+50 percent experience)" or "LOST", AnnualEvents.formatTime(w.rewardUntil))
	return w
end

AnnualEvents.register(ID, {
	npcs = {
		{ name = "Minzy", pos = { x = 32743, y = 31971, z = 12 } },
	},
	onStart = function(ctx)
		setWorld(freshWorld(ctx.occ))
		Game.broadcastMessage(MSG.begun, MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs), AnnualEvents.formatTime(ctx.rewardUntil))
	end,
	onActive = function(ctx)
		local w = runningWorld()
		if w.result == 0 then
			showAltars(w.ing)
		end
		raid.nextTick = os.time() + RAID_EVERY
		startTick()
		log("active: phase %d, %d/%d %s, result %d", w.phase, w.got, NEED, plural(w.ing), w.result)
	end,
	onInactive = function(ctx)
		raid.gen = raid.gen + 1
		raid.nextTick = 0
		clearAltars()
		clearRaid()
	end,
	onEnd = function(ctx)
		settle(ctx)
	end,
})

-- -----------------------------------------------------------------------------------------
-- /event (lib/command.lua): info, areas, test actions
-- -----------------------------------------------------------------------------------------
local function act(usage, run)
	return { usage = usage, run = run }
end

-- read by the GM test actions
AnnualEvents.internals.bewitched = {
	plural = plural,
	currentOcc = currentOcc,
	getWorld = getWorld,
	setWorld = setWorld,
	runningWorld = runningWorld,
	rewardActive = rewardActive,
	meOf = meOf,
	saveMe = saveMe,
	showAltars = showAltars,
	aliveRaid = aliveRaid,
	clearRaid = clearRaid,
	spawnRaid = spawnRaid,
	nextPhase = nextPhase,
	withBonus = withBonus,
	act = act,
	ID = ID,
	NEED = NEED,
	INGREDIENTS = INGREDIENTS,
	CAULDRON_POS = CAULDRON_POS,
	ALTARS = ALTARS,
	RAID_BOX = RAID_BOX,
	STATS = STATS,
	raid = raid,
}
