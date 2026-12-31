-- Orcsoberfest: bass fishing, festive points and Xaver's prizes.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time.
--
-- Official behaviour:
--   * Bass fishing: the rods stand on the shore near the arrival. A simple rod takes a worm and may give a
--     tiny bass (33 %); a stout rod takes a tiny bass and may give a small bass (23 %); an advanced rod takes
--     a small bass and may give a bass (10 %) and 10 festive points. The bait is used up even when nothing
--     bites. A white piece of cloth hangs on a used rod for 15 s; it cannot be used meanwhile. Success lines:
--     "A bass bites! ..." (tiny/small) and "A large one! ..." (bass). The fishing skill does not rise.
--   * Xaver: furniture ("furniture", then a colour, then the piece), treats ("treats"), gingerbread hearts
--     ("gingerbread hearts": buy one for 500 or have one inscribed), lots (10). Festive points are spent
--     only while the event runs.
--   * Lots (970 openings counted): nothing 959, leberkassemmel 6, plushies of a deepling 1 / a hydra 2 /
--     King Tibianus 2, the other three 0.
--   * Unicorn weisswurst: cannot be eaten; use = trembling effect (effect 10) + "Weisswurst is awesome!".
--   * Stockfish: a tiny bass, small bass or bass thrown on a campfire (1998-2000), also outside the event.
--
-- Item ids (12.20 assets): rods come as a handle (on the shore) and a line (in the water), 2 tiles apart;
-- the handle has a "with white cloth" twin. West-facing pairs: simple 32047/32046 (cloth 32052), stout
-- 32049/32048 (32053), advanced 32051/32050 (32054). South-facing pairs: simple 32056/32055 (32057), stout
-- 32059/32058 (32060), advanced 32062/32061 (32063). Furniture is handed out as a decoration kit (the item
-- unwraps in a house), like the other furniture NPCs.
--
-- Own defaults: the "nothing bites" line and every refusal line; the dialog lines of furniture, treats and
-- lots; inscribing a heart is free (the inscribed hearts list "500 festive points", which is the heart's
-- price); lots: one result per opening with the counted rates (leberkassemmel 0.6 %, each plushie
-- 0.09 %); one stockfish per fish.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local WORM, TINY, SMALL, BASS = 3492, 32045, 32044, 32043
local CLOTH_SECONDS = 15
local BASS_POINTS = 10

-- kind: 1 simple, 2 stout, 3 advanced
local KIND = {
	{ name = "simple fishing rod", bait = WORM, baitName = "a worm", catch = TINY, pct = 33 },
	{ name = "stout fishing rod", bait = TINY, baitName = "a tiny bass", catch = SMALL, pct = 23 },
	{ name = "advanced fishing rod", bait = SMALL, baitName = "a small bass", catch = BASS, pct = 10 },
}
O.FISHING = KIND

-- handle id -> { kind, cloth id }; line id -> { kind, offset to the handle }
local HANDLE = {
	[32047] = { 1, 32052 },
	[32049] = { 2, 32053 },
	[32051] = { 3, 32054 },
	[32056] = { 1, 32057 },
	[32059] = { 2, 32060 },
	[32062] = { 3, 32063 },
}
local LINE = {
	[32046] = { 1, -2, 0 },
	[32048] = { 2, -2, 0 },
	[32050] = { 3, -2, 0 },
	[32055] = { 1, 0, -2 },
	[32058] = { 2, 0, -2 },
	[32061] = { 3, 0, -2 },
}
local CLOTH = {}
for handle, h in pairs(HANDLE) do
	CLOTH[h[2]] = handle
end

-- a test hook can force the roll: Orcsoberfest.fishRoll = function(kind) return true|false end
O.fishRoll = nil

local function rollCatch(kind)
	if O.fishRoll then
		return O.fishRoll(kind)
	end
	return math.random(100) <= KIND[kind].pct
end

local function findHandle(pos, kind)
	local tile = Tile(pos)
	if not tile then
		return nil
	end
	for handle, h in pairs(HANDLE) do
		if h[1] == kind then
			local item = tile:getItemById(handle)
			if item then
				return item
			end
		end
	end
	return nil
end

local function restoreRod(pos, clothId, handleId)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(clothId)
	if item then
		item:transform(handleId)
	end
end

local fishing = Action()

function fishing.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local id = item:getId()
	if CLOTH[id] then
		player:sendTextMessage(MESSAGE_FAILURE, "Someone has just used this fishing rod. Give it a moment.")
		log("%s: the fishing rod is busy", player:getName())
		return true
	end
	local kind, handle
	if HANDLE[id] then
		kind, handle = HANDLE[id][1], item
	elseif LINE[id] then
		local l = LINE[id]
		kind = l[1]
		local p = item:getPosition()
		handle = findHandle(Position(p.x + l[2], p.y + l[3], p.z), kind)
		if not handle then
			local cloth = Tile(Position(p.x + l[2], p.y + l[3], p.z))
			if cloth then
				for clothId in pairs(CLOTH) do
					if cloth:getItemById(clothId) then
						player:sendTextMessage(MESSAGE_FAILURE, "Someone has just used this fishing rod. Give it a moment.")
						log("%s: the fishing rod is busy", player:getName())
						return true
					end
				end
			end
		end
	end
	if not kind then
		return false
	end
	local k = KIND[kind]
	if player:getItemCount(k.bait) < 1 then
		player:sendTextMessage(MESSAGE_FAILURE, string.format("You need %s to use this %s.", k.baitName, k.name))
		log("%s has no bait for a %s", player:getName(), k.name)
		return true
	end
	player:removeItem(k.bait, 1)
	if handle then
		local hp = handle:getPosition()
		local handleId = handle:getId()
		local clothId = HANDLE[handleId][2]
		handle:transform(clothId)
		addEvent(restoreRod, CLOTH_SECONDS * 1000, Position(hp.x, hp.y, hp.z), clothId, handleId)
	end
	local pos = item:getPosition()
	if rollCatch(kind) then
		player:addItem(k.catch, 1, true)
		pos:sendMagicEffect(CONST_ME_WATERSPLASH)
		if kind == 3 then
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "A large one! This one proves quite a challenge. Struggling but keeping up the pace. Finally you reel in your catch of the day!")
			if EventsScheduler.isActive(ID) then
				O.addPoints(player, BASS_POINTS, "bass")
			end
			if O.welcomeMark then
				O.welcomeMark(player, "bass")
			end
		else
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "A bass bites! Your eyes fixated on the fish, you wrestle, you fight. Finally he gets weary - a good catch!")
		end
		log("%s fished with a %s: caught %s", player:getName(), k.name, ItemType(k.catch):getName())
	else
		pos:sendMagicEffect(CONST_ME_LOSEENERGY)
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "Nothing bites. The bait is gone.")
		log("%s fished with a %s: nothing", player:getName(), k.name)
	end
	return true
end

for id in pairs(HANDLE) do
	fishing:id(id)
end
for id in pairs(LINE) do
	fishing:id(id)
end
for id in pairs(CLOTH) do
	fishing:id(id)
end
fishing:register()

-- -----------------------------------------------------------------------------------------
-- Stockfish: a bass on a campfire (any campfire, any time)
-- -----------------------------------------------------------------------------------------
local FISH = { [TINY] = true, [SMALL] = true, [BASS] = true }
local STOCKFISH = 32070

local campfire = MoveEvent()

function campfire.onAddItem(moveitem, tileitem, position)
	if not FISH[moveitem:getId()] then
		return true
	end
	local count = moveitem:getCount()
	moveitem:transform(STOCKFISH, count)
	position:sendMagicEffect(CONST_ME_HITBYFIRE)
	log("stockfish x%d made on the campfire at %d,%d,%d", count, position.x, position.y, position.z)
	return true
end

campfire:type("additem")
campfire:id(1998, 1999, 2000)
campfire:register()

-- -----------------------------------------------------------------------------------------
-- Lots and the unicorn weisswurst
-- -----------------------------------------------------------------------------------------
local LOTS = 32096
-- per 10000 openings (counted: 6 / 970 leberkassemmel, 5 / 970 plushies over six kinds)
local LOTS_TABLE = {
	{ 32068, 62 }, -- leberkassemmel
	{ 32764, 9 }, -- plushie of a deepling
	{ 32765, 9 }, -- plushie of a hydra
	{ 32075, 9 }, -- plushie of devovorga
	{ 32074, 9 }, -- plushie of gaz'haragoth
	{ 32076, 9 }, -- plushie of king tibianus
	{ 32077, 9 }, -- sight of surrender's plushie
}
O.lotsRoll = nil -- test hook: function() return 1..10000 end

local lots = Action()

function lots.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	item:remove(1)
	local r = O.lotsRoll and O.lotsRoll() or math.random(10000)
	local acc = 0
	for _, e in ipairs(LOTS_TABLE) do
		acc = acc + e[2]
		if r <= acc then
			player:addItem(e[1], 1, true)
			player:getPosition():sendMagicEffect(CONST_ME_GIFT_WRAPS)
			player:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("You won %s!", ItemType(e[1]):getArticle() ~= "" and (ItemType(e[1]):getArticle() .. " " .. ItemType(e[1]):getName()) or ItemType(e[1]):getName()))
			log("%s opened lots: %s", player:getName(), ItemType(e[1]):getName())
			return true
		end
	end
	player:getPosition():sendMagicEffect(CONST_ME_POFF)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, "A blank. Better luck next time!")
	log("%s opened lots: nothing", player:getName())
	return true
end

lots:id(LOTS)
lots:register()

local weisswurst = Action()

function weisswurst.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local pos = item:getPosition()
	if pos.x == CONTAINER_POSITION then
		pos = player:getPosition()
	end
	pos:sendMagicEffect(CONST_ME_HITAREA)
	player:say("Weisswurst is awesome!", TALKTYPE_MONSTER_SAY)
	log("%s used a unicorn weisswurst", player:getName())
	return true
end

weisswurst:id(32073)
weisswurst:register()

-- -----------------------------------------------------------------------------------------
-- Xaver's prizes
-- -----------------------------------------------------------------------------------------
local COLOURS = { "red", "green", "blue" }
local FURNITURE = {
	{ key = "chair", name = "traditional chair", price = 1500, ids = { red = 32135, green = 32131, blue = 32123 } },
	{ key = "rack", name = "traditional rack", price = 1800, ids = { red = 32146, green = 32144, blue = 32142 } },
	{ key = "table", name = "traditional table", price = 2500, ids = { red = 32141, green = 32140, blue = 32139 } },
	{ key = "hanging", name = "wall hangings", price = 1200, ids = { red = 32166, green = 32165, blue = 32164 } },
	{ key = "candelabra", name = "wooden candelabra", price = 2000, ids = { red = 32154, green = 32156, blue = 32152 } },
	{ key = "barrel", name = "beer barrel", price = 1300, ids = { red = 32148, green = 32148, blue = 32148 } },
}
local TREATS = {
	{ key = "candy", name = "candy floss", id = 32069, price = 100 },
	{ key = "mug", name = "empty beer mug", id = 32071, price = 450 },
	{ key = "leberkas", name = "leberkassemmel", id = 32068, price = 100 },
	{ key = "stockfish", name = "stockfish", id = STOCKFISH, price = 140 },
	{ key = "weisswurst", name = "unicorn weisswurst", id = 32073, price = 2000 },
}
local HEARTS = { red = 31961, green = 32066, blue = 32067 }
local INSCRIBED = { red = 32170, green = 32171, blue = 32172 }
local HEART_PRICE = 500
local LOTS_PRICE = 10
-- Xaver's five inscriptions, keyword first
local INSCRIPTIONS = {
	{ "love", "For my love, %s" },
	{ "survived", "%s survived the Orcsoberfest!" },
	{ "friend", "My friend %s went to the Orcsoberfest and this is all I got!" },
	{ "birthday", "Happy Birthday %s" },
	{ "greetings", "Greetings from Orcsoberfest, %s" },
}
O.PRIZES = { furniture = FURNITURE, treats = TREATS, hearts = HEARTS, inscribed = INSCRIBED, lots = LOTS_PRICE, heart = HEART_PRICE }

-- per player dialog state: { topic = "...", ... }
local talk = {}

local function say(npc, player, npcHandler, fmt, ...)
	O.npcSay(npc, player, select("#", ...) > 0 and string.format(fmt, ...) or fmt, npcHandler)
end

local function colourIn(msg)
	for _, c in ipairs(COLOURS) do
		if msg:find(c, 1, true) then
			return c
		end
	end
	return nil
end

local function pay(player, price, what)
	if O.points(player) < price then
		return false
	end
	O.addPoints(player, -price, what)
	return true
end

local function giveKit(player, furnitureId)
	local kit = Game.createItem(ITEM_DECORATION_KIT, 1)
	if not kit then
		return false
	end
	local name = ItemType(furnitureId):getName()
	kit:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION, "You bought this item from Xaver.\nUnwrap it in your own house to create a <" .. name .. ">.")
	kit:setCustomAttribute("unWrapId", furnitureId)
	if player:addItemEx(kit, true) ~= RETURNVALUE_NOERROR then
		return false
	end
	return true
end

local function confirm(npc, player, npcHandler, st)
	local pid = player:getId()
	if not EventsScheduler.isActive(ID) then
		talk[pid] = nil
		say(npc, player, npcHandler, "The festival is over, I cannot trade festive points now.")
		return true
	end
	if O.points(player) < st.price then
		talk[pid] = nil
		say(npc, player, npcHandler, "You do not have enough festive points. You have %d.", O.points(player))
		return true
	end
	local ok
	if st.kind == "kit" then
		ok = giveKit(player, st.id)
	else
		ok = player:addItem(st.id, st.count or 1, true) ~= nil
	end
	if not ok then
		talk[pid] = nil
		say(npc, player, npcHandler, "You cannot carry that. Make some room first.")
		return true
	end
	pay(player, st.price, st.what)
	talk[pid] = nil
	say(npc, player, npcHandler, st.thanks or "Here you are. Enjoy!")
	log("%s bought %s for %d festive points", player:getName(), st.what, st.price)
	return true
end

local function offer(npc, player, npcHandler, st, text)
	st.topic = "confirm"
	talk[player:getId()] = st
	say(npc, player, npcHandler, text)
	return true
end

function O.npcTalk(npc, player, message, npcHandler)
	local msg = message:lower()
	local pid = player:getId()
	local st = talk[pid]

	if st and st.topic == "confirm" then
		if msg == "yes" then
			return confirm(npc, player, npcHandler, st)
		end
		talk[pid] = nil
		if msg == "no" then
			say(npc, player, npcHandler, "Maybe later then.")
			return true
		end
		st = nil
	end

	if st and st.topic == "inscribe" then
		for _, ins in ipairs(INSCRIPTIONS) do
			local name
			local _, e = msg:find("^%s*" .. ins[1] .. "%s+")
			if e and e < #message then
				name = message:sub(e + 1)
			end
			if name then
				name = name:gsub("^%s+", ""):gsub("%s+$", ""):sub(1, 30)
				local heartId = HEARTS[st.colour]
				talk[pid] = nil
				if player:getItemCount(heartId) < 1 then
					say(npc, player, npcHandler, "You do not have a %s gingerbread heart with you.", st.colour)
					return true
				end
				local heart = Game.createItem(INSCRIBED[st.colour], 1)
				heart:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION, "'" .. string.format(ins[2], name) .. "'")
				if player:addItemEx(heart, true) ~= RETURNVALUE_NOERROR then
					say(npc, player, npcHandler, "You cannot carry that. Make some room first.")
					return true
				end
				player:removeItem(heartId, 1)
				say(npc, player, npcHandler, "Alright, there you go!")
				log("%s had a %s heart inscribed: %s", player:getName(), st.colour, string.format(ins[2], name))
				return true
			end
		end
		talk[pid] = nil
		st = nil
	end

	if st and st.topic == "hearts" then
		local c = colourIn(msg)
		if msg:find("buy", 1, true) and c then
			talk[pid] = nil
			return confirm(npc, player, npcHandler, { kind = "item", id = HEARTS[c], price = HEART_PRICE, what = c .. " gingerbread heart", thanks = "There you go, enjoy!" })
		end
		if msg:find("buy", 1, true) then
			talk[pid] = { topic = "heartbuy" }
			say(npc, player, npcHandler, "You can buy a red, green or blue gingerbread heart, it's %d festive points each!", HEART_PRICE)
			return true
		end
		if c then
			talk[pid] = { topic = "inscribe", colour = c }
			say(npc, player, npcHandler, "Excellent. I can personalise it with your own name or the name of one of your friends! Just say the keyword and a player name. What should I write? ...")
			say(npc, player, npcHandler, "'For my {love}, Name', 'Name {survived} the Orcsoberfest!', 'My {friend} Name went to the Orcsoberfest and this is all I got!' ...")
			say(npc, player, npcHandler, "'Happy {Birthday} Name' or '{Greetings} from Orcsoberfest, Name'")
			return true
		end
		talk[pid] = nil
		st = nil
	end

	if st and st.topic == "heartbuy" then
		local c = colourIn(msg)
		talk[pid] = nil
		if c then
			return confirm(npc, player, npcHandler, { kind = "item", id = HEARTS[c], price = HEART_PRICE, what = c .. " gingerbread heart", thanks = "There you go, enjoy!" })
		end
		st = nil
	end

	if st and st.topic == "colour" then
		local c = colourIn(msg)
		if c then
			talk[pid] = { topic = "piece", colour = c }
			say(npc, player, npcHandler, "%s it is. Which piece: a {chair}, a {rack}, a {table}, {wall hangings}, a {candelabra} or a {beer barrel}?", c:sub(1, 1):upper() .. c:sub(2))
			return true
		end
		talk[pid] = nil
		st = nil
	end

	if st and st.topic == "piece" then
		for _, f in ipairs(FURNITURE) do
			if msg:find(f.key, 1, true) then
				local name = f.key == "barrel" and f.name or (st.colour .. " " .. f.name)
				return offer(npc, player, npcHandler, { kind = "kit", id = f.ids[st.colour], price = f.price, what = name }, string.format("Do you want to buy a %s for %d festive points?", name, f.price))
			end
		end
		talk[pid] = nil
		st = nil
	end

	if st and st.topic == "treat" then
		for _, t in ipairs(TREATS) do
			if msg:find(t.key, 1, true) then
				return offer(npc, player, npcHandler, { kind = "item", id = t.id, price = t.price, what = t.name }, string.format("Do you want to buy %s for %d festive points?", t.name, t.price))
			end
		end
		talk[pid] = nil
		st = nil
	end

	-- topic starters
	if msg:find("gingerbread", 1, true) or msg:find("heart", 1, true) then
		talk[pid] = { topic = "hearts" }
		say(npc, player, npcHandler, "Very well! So, do you want me to personalise a {red}, {green} or {blue} gingerbread heart or {buy} a fresh one?")
		return true
	end
	if msg:find("furniture", 1, true) then
		talk[pid] = { topic = "colour" }
		say(npc, player, npcHandler, "Fine traditional furniture! Chairs, racks, tables, wall hangings and candelabras, and a beer barrel. Which colour do you like: {red}, {green} or {blue}?")
		return true
	end
	if msg:find("treat", 1, true) then
		talk[pid] = { topic = "treat" }
		say(npc, player, npcHandler, "I have {candy floss} for 100, an {empty beer mug} for 450, a {leberkassemmel} for 100, {stockfish} for 140 and a {unicorn weisswurst} for 2000 festive points. What would you like?")
		return true
	end
	if msg:find("lots", 1, true) then
		local n = tonumber(msg:match("(%d+)")) or 1
		n = math.max(1, math.min(n, 100))
		return offer(npc, player, npcHandler, { kind = "item", id = LOTS, count = n, price = n * LOTS_PRICE, what = n .. " lots" }, string.format("Do you want to buy %d lots for %d festive points?", n, n * LOTS_PRICE))
	end
	if msg:find("festive", 1, true) or msg:find("point", 1, true) or msg:find("prize", 1, true) or msg:find("trade", 1, true) then
		say(npc, player, npcHandler, "You have %d festive points. For festive points I have {furniture}, {treats}, {gingerbread hearts} and {lots}.", O.points(player))
		return true
	end
	return true
end
