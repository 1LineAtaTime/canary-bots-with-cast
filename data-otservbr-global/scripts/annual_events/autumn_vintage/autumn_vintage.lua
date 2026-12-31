--[[
	Annual Autumn Vintage (Oct 1 -> 8 and Oct 17 -> 24, rewards for 7 days)

	Official behaviour (Annual Autumn Vintage, "Bunch of Winterberries",
	"Pressed Winterberries", "Berrypest", "Emilie", "Gruffy", "Sugar", "Berry Picker"; the 2011
	news comments and the 2013 Portuguese-language revisions):
	  * Creatures drop Bunches of Winterberries (12252). Emilie, west of the Thais north gate, sends
	    a player with at least 3 bunches (not taken) to the Winterberry cellar (Canary's map has it:
	    32563-32602 / 31556-31594, z8). Gruffy there sends you back.
	  * Phase 1: bunches used on the moulds ("Squish!"), 10 per character per 22 h, 100 fill the vat
	    ("The winterberry vat is full! Stomping time!").
	  * Phase 2: tread the vat; each tile gets smoother as it is walked on (ground 12253 -> 12258) and
	    slips back if left alone. When every tile is smooth the load is done ("Alright you did it!
	    Good stompin' everyone!"). Too slow and the load is lost ("No no, now the winterberries ...").
	  * Phase 3 interruptions: sugar (take it from the sugar heap on the east side, one at a time, and
	    throw it into the vat), water (a bucket filled at the west fountains, poured on the vat) and
	    Berrypests (all must die). Treading pauses until the need is met.
	  * 40 loads (4000 bunches) by the end: health and mana potions +33 % for 7 days.
	  * Berry Picker: helped in three different years.

	Numbers nobody publishes (DEFAULTS, marked):
	  * bunch drop 5.25 % per kill (the official data loot-statistics revisions of the 2011 event weeks,
	    pooled 378 / 7197 kills);
	  * one step advances a tile one stage (5 stages); a tile left alone for 180 s slips back one
	    stage ("some minutes", the Portuguese-language data);
	  * a load is lost 30 min after the vat filled;
	  * one interruption at 33 % and one at 66 % of the vat smooth, sugar / water / pests at random;
	    5 sugars, 5 buckets of water, 6 Berrypests;
	  * after a load the vat needs 240 s before the next berries (a video: 3-5 min).

	State
	  player KV `autumn_vintage`/`me` = { dayStart, dayCount, delivered, years = { [year] = true } }
	  world  KV `autumn_vintage`/`world` = { occ, loads, berries, result (1 WON / 2 LOST), rewardUntil }
	  The vat (tile stages, phase, need) lives in memory; a restart while treading starts the load over.

	Hooks in stock scripts (one guarded line each): data/scripts/actions/items/potions.lua (amount),
	data-otservbr-global/scripts/actions/other/fluids.lua (fountain / vat water).

	GM: /event info|start|stop autumn_vintage; test actions `/event <action> autumn_vintage [args]`:
	    berries <n> | loads <n> | need <sugar|water|pests> [n] | killpests | smooth | regress | daily | reset
]]

local function eventLog(fmt, ...)
	logger.info("[Annual Events] {}", string.format(fmt, ...))
end

local function eventWarn(fmt, ...)
	logger.warn("[Annual Events] {}", string.format(fmt, ...))
end

local ID = "autumn_vintage"

local BUNCH, SUGAR = 12252, 12275
local DROP_CHANCE = 5250 -- of 100000 (DEFAULT from data, see header)
local DAILY, DAY_SECS = 10, 22 * 3600
local ENTRY_MIN = 3
local LOAD_BERRIES, WORLD_GOAL = 100, 40
local ROUGH, SMOOTH = 12253, 12258
local REGRESS_SECS, TICK_MS = 180, 10000
local LOAD_TIMEOUT, VAT_PAUSE = 30 * 60, 240
local NEED_AT = { 33, 66 }
local NEED_AMOUNT = { sugar = 5, water = 5 }
local PESTS = 6
local POTION_PCT = 133

local CELLAR = { x1 = 32563, y1 = 31556, x2 = 32602, y2 = 31594, z = 8 }
local VAT = { x1 = 32572, y1 = 31565, x2 = 32593, y2 = 31585, z = 8 }
local SUGAR_BOX = { x1 = 32596, y1 = 31567, x2 = 32601, y2 = 31578, z = 8 }
local FOUNTAINS = { [1923] = true, [1925] = true }
local MOULD = 7818
local TUB_POS = { x = 32585, y = 31557, z = 8 }
local TUB = { 12277, 12278, 12279, 12280, 12281 } -- 0-9, 10-19, 20-29, 30-39, 40+ loads
local TUB_MAP = 12279
local CELLAR_ARRIVAL = { x = 32570, y = 31570, z = 8 }
local THAIS_ARRIVAL = { x = 32359, y = 32184, z = 7 }

local DROPPERS = {}
for _, n in ipairs({
	"azure frog",
	"badger",
	"bat",
	"bonelord",
	"crystal spider",
	"deepling guard",
	"deepling scout",
	"deepling spellsinger",
	"deepling worker",
	"dragon lord",
	"dragon",
	"dragon hatchling",
	"elder bonelord",
	"frost dragon hatchling",
	"frost dragon",
	"frost troll",
	"frost giant",
	"frost giantess",
	"ice witch",
	"island troll",
	"killer caiman",
	"lancer beetle",
	"lizard chosen",
	"lizard high guard",
	"lizard legionnaire",
	"mutated bat",
	"blue djinn",
	"orchid frog",
	"penguin",
	"dire penguin",
	"polar bear",
	"quara constrictor",
	"renegade quara constrictor",
	"quara mantassin",
	"renegade quara mantassin",
	"quara mantassin scout",
	"sandcrawler",
	"squirrel",
	"terror bird",
	"thornback tortoise",
	"tortoise",
	"winter wolf",
	"yeti",
}) do
	DROPPERS[n] = true
end

local MSG = {
	squish = "Squish!",
	daily = "You already delivered all of your winterberries for today.",
	full = "The winterberry vat is full! Stomping time!",
	enough = "There are enough winterberries already - we need to tread them! Quickly now!",
	sugar = "WE NEED SUGAR!! Get some sugar from there at the right and add them to the winterberries! Quickly now!",
	sugarOk = "Good, enough sugar there! TIME TO STOMP!",
	water = "WE ARE OUT OF WATER!! You need to add fresh water to the winterberries! Buckets and water are down on the left! Hurry!",
	waterOk = "Alright, enough water! TIME TO STOMP!",
	pests = "BERRY PESTS!!! You need to defeat them, all them!",
	pestsOk = "They are gone! Great! Now you can continue stomping!",
	done = "Alright you did it! Good stompin' everyone!",
	lost = "No no, now the winterberries lost too much of their power before we could finish this. We need more berries now.",
	begun = "The Annual Autumn Vintage has begun! Grab those winterberries and find your nearest berry stomping assistant!",
	won = "The Annual Autumn Vintage is over! More than enough winterberries have been processed! Congratulations!",
	failed = "The Annual Autumn Vintage is over! Unfortunately, barely enough winterberries have been processed. Better luck next time!",
	escort = "After an exciting and exhausting day of stomping berries, kind Emilie of the Winterberry Society escorts you back to Thais.",
	-- own wording (no source)
	pause = "The vat is being emptied. Come back with your berries in a few minutes.",
	oneSugar = "You can only carry one of these at a time.",
	faded = "The winterberries have lost their magic.",
}

AUTUMN_VINTAGE_STATS = AUTUMN_VINTAGE_STATS or { bunches = 0, steps = 0 }
local STATS = AUTUMN_VINTAGE_STATS

local function log(fmt, ...)
	eventLog("autumn_vintage: " .. fmt, ...)
end

local function inBox(pos, b)
	return pos and pos.z == b.z and pos.x >= b.x1 and pos.x <= b.x2 and pos.y >= b.y1 and pos.y <= b.y2
end

-- -----------------------------------------------------------------------------------------
-- World and player state
-- -----------------------------------------------------------------------------------------
local function currentOcc()
	local w = AnnualEvents.window(ID)
	return w and w.occ or 0
end

local function getWorld()
	local w = kv.scoped(ID):get("world")
	if type(w) ~= "table" then
		w = { occ = 0, loads = 0, berries = 0, result = 0, rewardUntil = 0 }
	end
	w.loads = tonumber(w.loads) or 0
	w.berries = tonumber(w.berries) or 0
	return w
end

local function setWorld(w)
	kv.scoped(ID):set("world", w)
end

local function runningWorld()
	local w = getWorld()
	local occ = currentOcc()
	if occ ~= 0 and w.occ ~= occ then
		w = { occ = occ, loads = 0, berries = 0, result = 0, rewardUntil = 0 }
		setWorld(w)
	end
	return w
end

local function meOf(player)
	local r = player:kv():scoped(ID):get("me")
	if type(r) ~= "table" then
		r = {}
	end
	r.dayStart = tonumber(r.dayStart) or 0
	r.dayCount = tonumber(r.dayCount) or 0
	r.delivered = tonumber(r.delivered) or 0
	if type(r.years) ~= "table" then
		r.years = {}
	end
	return r
end

local function saveMe(player, r)
	player:kv():scoped(ID):set("me", r)
end

-- helped this year (berries, treading, sugar or water): Berry Picker after three years
local function helped(player)
	-- bots too (a playerbot's help counts like a player's)
	local r = meOf(player)
	local year = tostring(os.date("*t").year)
	if r.years[year] then
		return
	end
	r.years[year] = true
	saveMe(player, r)
	local n = 0
	for _ in pairs(r.years) do
		n = n + 1
	end
	log("%s helped in %s (%d years)%s", player:getName(), year, n, player:isBotPlayer() and " bot" or "")
	if n >= 3 and not player:hasAchievement("Berry Picker") then
		player:addAchievement("Berry Picker")
	end
end

local function rewardActive(now)
	local w = getWorld()
	return w.result == 1 and (now or os.time()) < (tonumber(w.rewardUntil) or 0) and not EventsScheduler.isActive(ID), w
end

-- -----------------------------------------------------------------------------------------
-- The vat
-- -----------------------------------------------------------------------------------------
local vat = AUTUMN_VINTAGE_VAT or { phase = "fill", tiles = nil, last = {}, need = nil, needLeft = 0, needsDone = {}, pests = {}, fullAt = 0, pauseUntil = 0 }
AUTUMN_VINTAGE_VAT = vat

local function cellarPlayers()
	local list = {}
	for _, p in ipairs(Game.getPlayers()) do
		if inBox(p:getPosition(), CELLAR) then
			list[#list + 1] = p
		end
	end
	return list
end

local function cellarSay(text)
	for _, p in ipairs(cellarPlayers()) do
		p:sendTextMessage(MESSAGE_EVENT_ADVANCE, text)
	end
	log("cellar: %s", text)
end

local function scanVat()
	if vat.tiles then
		return vat.tiles
	end
	vat.tiles = {}
	for x = VAT.x1, VAT.x2 do
		for y = VAT.y1, VAT.y2 do
			local tile = Tile(Position(x, y, VAT.z))
			local g = tile and tile:getGround()
			if g and g:getId() >= ROUGH and g:getId() <= SMOOTH then
				vat.tiles[#vat.tiles + 1] = Position(x, y, VAT.z)
			end
		end
	end
	log("vat: %d tiles", #vat.tiles)
	return vat.tiles
end

local function key(pos)
	return pos.x * 100000 + pos.y
end

local function stageAt(pos)
	local tile = Tile(pos)
	local g = tile and tile:getGround()
	return g and g:getId() or 0, g
end

local function setAll(id)
	for _, pos in ipairs(scanVat()) do
		local _, g = stageAt(pos)
		if g and g:getId() ~= id then
			g:transform(id)
		end
	end
end

local function smoothShare()
	local tiles, smooth = scanVat(), 0
	for _, pos in ipairs(tiles) do
		if stageAt(pos) == SMOOTH then
			smooth = smooth + 1
		end
	end
	return smooth, #tiles
end

local function setTub(loads)
	local tile = Tile(Position(TUB_POS))
	local g = tile and tile:getGround()
	local want = TUB[math.min(#TUB, math.floor(loads / 10) + 1)]
	if g and g:getId() ~= want then
		g:transform(want)
	end
end

local function clearPests()
	for _, cid in ipairs(vat.pests) do
		local m = Monster(cid)
		if m then
			m:remove()
		end
	end
	vat.pests = {}
end

-- AutumnVintage.onVatChange(view), optional: called on every change of the vat (fill, treading, a need, its end, the
-- pause) with { phase ("fill" | "tread" | "pause"), need ("" | "sugar" | "water" | "pests"), left (of that need) }.
local function mirrorVat()
	if AutumnVintage and AutumnVintage.onVatChange then
		AutumnVintage.onVatChange({ phase = vat.phase or "fill", need = vat.need or "", left = vat.needLeft or 0 })
	end
end

local function toFill(reason)
	clearPests()
	vat.phase, vat.need, vat.needLeft, vat.needsDone = "fill", nil, 0, {}
	vat.last = {}
	setAll(SMOOTH)
	mirrorVat()
	log("vat back to filling (%s)", reason)
end

local function startNeed(kind)
	vat.need = kind
	if kind == "pests" then
		vat.pests = {}
		local tiles = scanVat()
		for _ = 1, PESTS do
			local pos = tiles[math.random(#tiles)]
			local m = Game.createMonster("Berrypest", pos, false, true)
			if m then
				vat.pests[#vat.pests + 1] = m:getId()
			end
		end
		vat.needLeft = #vat.pests
		cellarSay(MSG.pests)
	else
		vat.needLeft = NEED_AMOUNT[kind]
		cellarSay(MSG[kind])
	end
	mirrorVat()
	log("need %s (%d)", kind, vat.needLeft)
end

local function needMet()
	local kind = vat.need
	vat.need, vat.needLeft = nil, 0
	-- the pause must not cost the treaders their progress
	local now = os.time()
	for k in pairs(vat.last) do
		vat.last[k] = now
	end
	mirrorVat()
	cellarSay(MSG[kind .. "Ok"])
end

local function startTreading()
	vat.phase, vat.fullAt, vat.need, vat.needsDone = "tread", os.time(), nil, {}
	local now = os.time()
	vat.last = {}
	for _, pos in ipairs(scanVat()) do
		vat.last[key(pos)] = now
	end
	setAll(ROUGH)
	mirrorVat()
	cellarSay(MSG.full)
end

local function loadDone()
	local w = AutumnVintage.addLoads(1)
	w.berries = 0
	setWorld(w)
	cellarSay(MSG.done)
	log("load done: %d/%d loads", w.loads, WORLD_GOAL)
	clearPests()
	vat.phase, vat.need, vat.pauseUntil = "pause", nil, os.time() + VAT_PAUSE
	setAll(SMOOTH)
	mirrorVat()
end

local function loadLost()
	local w = runningWorld()
	w.berries = 0
	setWorld(w)
	cellarSay(MSG.lost)
	toFill("load lost")
end

local function checkProgress()
	local smooth, total = smoothShare()
	if total == 0 then
		return
	end
	if smooth >= total then
		loadDone()
		return
	end
	local pct = smooth * 100 / total
	for i, at in ipairs(NEED_AT) do
		if pct >= at and not vat.needsDone[i] and not vat.need then
			vat.needsDone[i] = true
			local kinds = { "sugar", "water", "pests" }
			startNeed(kinds[math.random(#kinds)])
			return
		end
	end
end

local function tick()
	if not EventsScheduler.isActive(ID) then
		return
	end
	local now = os.time()
	if vat.phase == "pause" and now >= vat.pauseUntil then
		vat.phase = "fill"
		mirrorVat()
		log("vat ready for berries")
	elseif vat.phase == "tread" then
		if now - vat.fullAt >= LOAD_TIMEOUT then
			loadLost()
			return
		end
		if vat.need == "pests" then
			local alive = 0
			for _, cid in ipairs(vat.pests) do
				if Monster(cid) then
					alive = alive + 1
				end
			end
			vat.needLeft = alive
			if alive == 0 then
				vat.pests = {}
				needMet()
			end
			return
		elseif vat.need then
			return
		end
		local slipped = 0
		for _, pos in ipairs(scanVat()) do
			local k = key(pos)
			local id, g = stageAt(pos)
			if g and id > ROUGH and now - (vat.last[k] or now) >= REGRESS_SECS then
				g:transform(id - 1)
				vat.last[k] = now
				slipped = slipped + 1
			end
		end
		if slipped > 0 then
			log("%d vat tiles slipped back", slipped)
		end
	end
end

local function startTick()
	mirrorVat() -- a value kept from before a restart is stale: the vat starts over in memory
	vat.tickGen = (vat.tickGen or 0) + 1
	local gen = vat.tickGen
	local function loop()
		if gen ~= vat.tickGen or not EventsScheduler.isActive(ID) then
			return
		end
		tick()
		addEvent(loop, TICK_MS)
	end
	addEvent(loop, TICK_MS)
end

-- -----------------------------------------------------------------------------------------
-- Actions and moves
-- -----------------------------------------------------------------------------------------
local bunch = Action()
function bunch.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not EventsScheduler.isActive(ID) then
		item:remove()
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.faded)
		log("%s used winterberries after the event: removed", player:getName())
		return true
	end
	if not (type(target) == "userdata" and target.getId and target:getId() == MOULD and inBox(toPosition, CELLAR)) then
		return false
	end
	if vat.phase == "tread" then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.enough)
		return true
	elseif vat.phase == "pause" then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.pause)
		return true
	end
	local r = meOf(player)
	local now = os.time()
	if now - r.dayStart >= DAY_SECS then
		r.dayStart, r.dayCount = now, 0
	end
	if r.dayCount >= DAILY then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.daily)
		log("%s: daily limit reached", player:getName())
		return true
	end
	item:remove(1)
	r.dayCount = r.dayCount + 1
	r.delivered = r.delivered + 1
	saveMe(player, r)
	helped(player)
	local w = runningWorld()
	w.berries = w.berries + 1
	setWorld(w)
	STATS.bunches = STATS.bunches + 1
	toPosition:sendMagicEffect(CONST_ME_HITBYPOISON)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.squish)
	log("%s squished a bunch (%d today, vat %d/%d)", player:getName(), r.dayCount, w.berries, LOAD_BERRIES)
	if w.berries >= LOAD_BERRIES then
		startTreading()
	end
	return true
end
bunch:id(BUNCH)
bunch:register()

-- the sugar heap (east side of the cellar)
local sugarHeap = Action()
function sugarHeap.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not inBox(item:getPosition(), SUGAR_BOX) then
		return false
	end
	if not EventsScheduler.isActive(ID) then
		return true
	end
	if player:getItemCount(SUGAR) > 0 then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.oneSugar)
		return true
	end
	player:addItem(SUGAR, 1)
	log("%s took sugar", player:getName())
	return true
end
for id = 12262, 12274 do
	sugarHeap:id(id)
end
sugarHeap:register()

-- sugar thrown into the vat (the sugar is not usable, so it is moved onto the vat)
local sugarIn = EventCallback("AnnualAutumnVintageSugar")
function sugarIn.playerOnItemMoved(player, item, count, fromPosition, toPosition, fromCylinder, toCylinder)
	if not item or item:getId() ~= SUGAR or not inBox(toPosition, VAT) then
		return
	end
	item:remove()
	toPosition:sendMagicEffect(CONST_ME_POFF)
	if vat.phase == "tread" and vat.need == "sugar" then
		vat.needLeft = vat.needLeft - 1
		helped(player)
		log("sugar added by %s (%d left)", player:getName(), vat.needLeft)
		if vat.needLeft <= 0 then
			needMet()
		end
	else
		log("sugar thrown in, not needed")
	end
end
sugarIn:register()

-- treading
local tread = MoveEvent()
function tread.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or vat.phase ~= "tread" or vat.need or not inBox(position, VAT) then
		return true
	end
	local id, g = stageAt(position)
	vat.last[key(position)] = os.time()
	STATS.steps = STATS.steps + 1
	if g and id < SMOOTH then
		g:transform(id + 1)
		if id + 1 == SMOOTH then
			helped(player)
			checkProgress()
		end
	end
	return true
end
tread:type("stepin")
for id = ROUGH, SMOOTH do
	tread:id(id)
end
tread:register()

AutumnVintage = AutumnVintage or {}

-- fluids.lua: a fountain fills the bucket, the bucket waters the vat
function AutumnVintage.onFluidUse(player, item, target, toPosition)
	if not EventsScheduler.isActive(ID) or not inBox(toPosition, CELLAR) or type(target) ~= "userdata" then
		return false
	end
	if FOUNTAINS[target.itemid] and item.type == 0 then
		item:transform(item.itemid, FLUID_WATER)
		toPosition:sendMagicEffect(CONST_ME_LOSEENERGY)
		log("%s filled a bucket", player:getName())
		return true
	end
	if inBox(toPosition, VAT) and item.type == FLUID_WATER then
		item:transform(item.itemid, 0)
		toPosition:sendMagicEffect(CONST_ME_WATERSPLASH)
		if vat.phase == "tread" and vat.need == "water" then
			vat.needLeft = vat.needLeft - 1
			helped(player)
			log("water added by %s (%d left)", player:getName(), vat.needLeft)
			if vat.needLeft <= 0 then
				needMet()
			end
		else
			log("water poured, not needed")
		end
		return true
	end
	return false
end

-- n more loads processed: returns the world record
function AutumnVintage.addLoads(n)
	local w = runningWorld()
	w.loads = w.loads + n
	setWorld(w)
	if EventsScheduler.isActive(ID) then
		setTub(w.loads)
	end
	return w
end

-- potions.lua: health / mana amount in percent
local potionLogAt = {}
function AutumnVintage.potionPct(player)
	if rewardActive() then
		-- logged for real players only, once a minute each (bots drink a lot)
		if player and not player:isBotPlayer() and os.time() >= (potionLogAt[player:getGuid()] or 0) + 60 then
			potionLogAt[player:getGuid()] = os.time()
			log("won world: potion +33 percent for %s", player:getName())
		end
		return POTION_PCT
	end
	return 100
end

-- the NPCs
function AutumnVintage.statusText()
	local loads = EventsScheduler.isActive(ID) and runningWorld().loads or getWorld().loads
	if loads == 0 then
		return "As of now, no berries have been processed. Try to find some winterberries and join the Winterberry Society in their everlasting struggle to provide even better potions for everyone!"
	elseif loads >= WORLD_GOAL then
		return string.format("Wow, we already have more than enough juice to refine all the potions for everyone! %d loads of berries have been processed so far. Great job!", loads)
	end
	return string.format("As of now, %d loads have been processed. Keep it up!", loads)
end

function AutumnVintage.canEnter(player)
	return player:getItemCount(BUNCH) >= ENTRY_MIN
end

function AutumnVintage.toCellar(player)
	player:teleportTo(Position(CELLAR_ARRIVAL))
	Position(CELLAR_ARRIVAL):sendMagicEffect(CONST_ME_TELEPORT)
	log("%s sent to the cellar", player:getName())
end

function AutumnVintage.toThais(player)
	player:teleportTo(Position(THAIS_ARRIVAL))
	Position(THAIS_ARRIVAL):sendMagicEffect(CONST_ME_TELEPORT)
	log("%s sent back to Thais", player:getName())
end

-- -----------------------------------------------------------------------------------------
-- Drops, login
-- -----------------------------------------------------------------------------------------
local drop = EventCallback("AnnualAutumnVintageDrop")
function drop.monsterOnDropLoot(monster, corpse)
	if not monster or not corpse or not DROPPERS[monster:getName():lower()] or not EventsScheduler.isActive(ID) then
		return
	end
	local player = Player(corpse:getCorpseOwner())
	if not player or not player:canReceiveLoot() then
		return
	end
	-- a full corpse takes no event drop (Container:addItem raises a Lua error on a full corpse; arm)
	if corpse:getEmptySlots() == 0 then
		return
	end
	if math.random(1, 100000) <= DROP_CHANCE then
		corpse:addItem(BUNCH, 1)
	end
end
drop:register()

local login = CreatureEvent("AnnualAutumnVintageLogin")
function login.onLogin(player)
	if EventsScheduler.isActive(ID) then
		player:sendTextMessage(MESSAGE_LOGIN, MSG.begun)
	elseif inBox(player:getPosition(), CELLAR) then
		AutumnVintage.toThais(player)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.escort)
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
		w = { occ = ctx.occ, loads = 0, berries = 0 }
	end
	w.result = (tonumber(w.loads) or 0) >= WORLD_GOAL and 1 or 2
	local until_ = ctx and ctx.rewardUntil or 0
	w.rewardUntil = (until_ and until_ > os.time()) and until_ or (os.time() + 7 * 86400)
	setWorld(w)
	Game.broadcastMessage(w.result == 1 and MSG.won or MSG.failed, MESSAGE_EVENT_ADVANCE)
	log("ended: %d/%d loads -> %s until %s", w.loads, WORLD_GOAL, w.result == 1 and "WON (+33 percent potions)" or "LOST", AnnualEvents.formatTime(w.rewardUntil))
	return w
end

local function closeCellar()
	clearPests()
	for _, p in ipairs(cellarPlayers()) do
		AutumnVintage.toThais(p)
		p:sendTextMessage(MESSAGE_EVENT_ADVANCE, MSG.escort)
	end
	setAll(SMOOTH)
	local tile = Tile(Position(TUB_POS))
	local g = tile and tile:getGround()
	if g and g:getId() ~= TUB_MAP then
		g:transform(TUB_MAP)
	end
	vat.phase, vat.need = "fill", nil
end

AnnualEvents.register(ID, {
	npcs = {
		{ name = "Emilie", pos = { x = 32358, y = 32183, z = 7 } },
		{ name = "Gruffy", pos = { x = 32569, y = 31566, z = 8 } },
	},
	onStart = function(ctx)
		setWorld({ occ = ctx.occ, loads = 0, berries = 0, result = 0, rewardUntil = 0 })
		Game.broadcastMessage(MSG.begun, MESSAGE_EVENT_ADVANCE)
		log("started occurrence %s, ends %s, rewards until %s", AnnualEvents.formatTime(ctx.occ), AnnualEvents.formatTime(ctx.endTs), AnnualEvents.formatTime(ctx.rewardUntil))
	end,
	onActive = function(ctx)
		local w = runningWorld()
		scanVat()
		setTub(w.loads)
		if w.berries >= LOAD_BERRIES then
			startTreading()
		else
			toFill("event active")
		end
		startTick()
	end,
	onInactive = function(ctx)
		closeCellar()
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
AnnualEvents.internals.autumn_vintage = {
	currentOcc = currentOcc,
	getWorld = getWorld,
	setWorld = setWorld,
	runningWorld = runningWorld,
	meOf = meOf,
	saveMe = saveMe,
	rewardActive = rewardActive,
	scanVat = scanVat,
	stageAt = stageAt,
	smoothShare = smoothShare,
	setTub = setTub,
	clearPests = clearPests,
	startNeed = startNeed,
	startTreading = startTreading,
	act = act,
	ID = ID,
	BUNCH = BUNCH,
	SUGAR = SUGAR,
	LOAD_BERRIES = LOAD_BERRIES,
	WORLD_GOAL = WORLD_GOAL,
	SMOOTH = SMOOTH,
	VAT = VAT,
	TUB_POS = TUB_POS,
	CELLAR_ARRIVAL = CELLAR_ARRIVAL,
	THAIS_ARRIVAL = THAIS_ARRIVAL,
	STATS = STATS,
	vat = vat,
}
