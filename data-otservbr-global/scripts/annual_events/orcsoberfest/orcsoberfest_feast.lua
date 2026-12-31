-- Orcsoberfest: King Chuck's feast.
-- Uses the Orcsoberfest table of orcsoberfest.lua at run time; the creatures are in
-- data-otservbr-global/monster/event_creatures/orcsoberfest_feast.lua. Calls Orcsoberfest.feastReward and
-- Orcsoberfest.welcomeMark(player, "chuck") (orcsoberfest_rewards.lua) when the Orger Treasure appears.
--
-- Official behaviour:
--   * 1 to 5 players, once every hour, up to 3 times in a 20 hour span; the 20 hour cooldown starts counting
--     after the day's last attempt. King Chuck cannot be fed the same ingredient five times in a row. The way
--     in is the teleport on the west side of the Feeding Grounds' second floor. Stages: Stew -> Beer -> Stew
--     -> Beer -> Angry King Chuck -> Stew -> Beer -> Stew -> Beer -> Angry King Chuck -> Orger Treasure; 10
--     minutes for all of it, failures cost time.
--     Stew Time: the Orc Cook in the south-west yells which ingredient or wood the King wants in the cauldron
--     in the middle; the ingredients lie on four tables, one per side (north frog, mango, flour, cheese, fish;
--     west garlic, vinegar, slime, ham, mushroom; east banana, boar meat, peas, old boots; south herb, peanut,
--     bone, egg, tomato; wood in the south-east corner by the teleport). There is little time to take the
--     ingredient from the table and use it on the cauldron; the ingredients from the tables are not the
--     regular items; after 5 ingredients the next stage. Beer Elementals: 4 Rampaging Beer Elementals; lured
--     onto the floor traps they become Captured Beers, which run away from you and must be herded to the
--     barrels in the north-west; 3 hits by an elemental cost 1 minute. Angry King Chuck: King Chuck leaves
--     his place; the barrel near the Orc Cook makes a Strong Orger Beer appear around the cauldron; lured to
--     it he drinks it; after 5 he calms down and goes back. A player he hits a few times is kicked out of
--     the room. Orger Treasure: after the second calm king, south of the cauldron; a lot of health, but it
--     does not hit back.
--   * The wood is used from the south-east corner by the teleport; one item at a time; a wrong or missing
--     ingredient is a penalty for everyone; the traps stay armed for a short time and stepping on an armed
--     trap disarms it; the elemental's hit is a penalty point; King Chuck rests in the north-east; past a
--     penalty limit a participant is thrown out; the Traditional Set piece comes as soon as the Orger
--     Treasure appears (no need to destroy it); who took part in destroying the chest gets 100 Festive
--     Points.
--   * Orger Treasure: 50000 hp, immobile, loot violet gem always, six plushies rare.
--
-- Map (LuN's island, z10): the lever room 33759-33775 x 31105-31119 (lever 33766,31110, its teleport
-- 33768,31118 back to the Feeding Grounds); the arena 33788-33811 x 31100-31125 (14 floor traps, beer casks in
-- the north-west, the four counters, ovens in the south-west, the teleport 33807,31122). The cauldron, King
-- Chuck, the Orc Cook, the ingredients, the wood and the beer barrel are placed by this script at island load.
--
-- Own defaults (not published):
--   * a wish lasts 30 s; a missed or wrong one costs 30 s of the feast; the next wish 3 s after a delivery;
--   * every 3 elemental hits cost 60 s; an elemental or the angry king hits a player next to it every 2 s;
--   * 3 hits by the angry king throw that player out; the traps stay armed 20 s;
--   * the captured beers count as delivered in 33789-33795 x 31101-31106 (by the casks);
--   * one strong orger beer at a time, 2-4 tiles from the cauldron; the king drinks it from 1 tile;
--   * the treasure stays until the time is up; after it is destroyed everyone has 60 s to loot, then is sent to
--     the lever room; the 100 points go to everyone in its damage map; the Welcome mark `chuck` comes with the
--     Traditional Set piece (when the treasure appears);
--   * the pieces of wood are the same item as the wood pile's (32002); the lines.
local ID = "orcsoberfest"
Orcsoberfest = Orcsoberfest or {}
local O = Orcsoberfest

local function log(fmt, ...)
	logger.info("[Annual Events] {}", string.format("orcsoberfest: " .. fmt, ...))
end

local LEVER_UP, LEVER_DOWN = 8911, 8912
local TRAP, TRAP_ARMED, TRAP_SPRUNG = 31924, 31927, 31925
local BARREL = 32004
local CAULDRON = { 22255, 22256, 22257, 22258 }

local FT = {
	seconds = 10 * 60,
	maxPlayers = 5,
	hourCooldown = 60 * 60,
	dayCooldown = 20 * 60 * 60,
	perDay = 3,
	wishSeconds = 30,
	wishPenalty = 30,
	wishGap = 3,
	stewNeed = 5,
	elementals = 4,
	elementalHits = 3,
	elementalPenalty = 60,
	chuckHits = 3,
	hitEvery = 2,
	drinks = 5,
	trapSeconds = 20,
	lootSeconds = 60,
	treasurePoints = 100,
	tickMs = 500,
}
O.FEAST = FT

local P = {
	lever = Position(33766, 31110, 10),
	lobby = Position(33768, 31115, 10), -- lever room landing
	lobbyExit = Position(33768, 31118, 10), -- lever room teleport -> the Feeding Grounds
	arrive = Position(33800, 31119, 10), -- arena landing
	arenaExit = Position(33807, 31122, 10),
	cauldron = Position(33799, 31111, 10), -- top-left of the 2x2 cauldron
	chuck = Position(33807, 31106, 10),
	cook = Position(33791, 31121, 10),
	barrel = Position(33792, 31120, 10),
	treasure = Position(33799, 31114, 10),
	wood = Position(33809, 31120, 10),
}
local LOBBY = { fromX = 33759, toX = 33775, fromY = 31105, toY = 31119, z = 10 }
local ARENA = { fromX = 33788, toX = 33811, fromY = 31100, toY = 31125, z = 10 }
local CASKS = { fromX = 33789, toX = 33795, fromY = 31101, toY = 31106, z = 10 }

-- pile on the table -> the ingredient you take; label = what the Orc Cook yells
local INGREDIENTS = {
	{ pile = 31963, item = 31964, label = "a spicy frog", at = Position(33797, 31103, 10) },
	{ pile = 31965, item = 31966, label = "a mango", at = Position(33798, 31103, 10) },
	{ pile = 31977, item = 31978, label = "some flour", at = Position(33799, 31103, 10) },
	{ pile = 31987, item = 31988, label = "some cheese", at = Position(33800, 31103, 10) },
	{ pile = 31971, item = 31972, label = "a fish", at = Position(33801, 31103, 10) },
	{ pile = 31973, item = 31974, label = "some garlic", at = Position(33790, 31110, 10) },
	{ pile = 31975, item = 31976, label = "some vinegar", at = Position(33790, 31111, 10) },
	{ pile = 31967, item = 31968, label = "some smelly slime", at = Position(33790, 31112, 10) },
	{ pile = 31979, item = 31980, label = "a ham", at = Position(33790, 31114, 10) },
	{ pile = 31981, item = 31982, label = "a red mushroom", at = Position(33790, 31115, 10) },
	{ pile = 31993, item = 31994, label = "a banana", at = Position(33809, 31110, 10) },
	{ pile = 31995, item = 31996, label = "some boar meat", at = Position(33809, 31111, 10) },
	{ pile = 31997, item = 31998, label = "some peas", at = Position(33809, 31112, 10) },
	{ pile = 31999, item = 32000, label = "some old boots", at = Position(33809, 31113, 10) },
	{ pile = 31983, item = 31984, label = "a raven herb", at = Position(33796, 31122, 10) },
	{ pile = 31985, item = 31986, label = "a peanut", at = Position(33797, 31122, 10) },
	{ pile = 31969, item = 31970, label = "a bone", at = Position(33798, 31122, 10) },
	{ pile = 31989, item = 31990, label = "an egg", at = Position(33799, 31122, 10) },
	{ pile = 31991, item = 31992, label = "a tomato", at = Position(33800, 31122, 10) },
	{ pile = 32001, item = 32002, label = "some wood", at = P.wood },
}
local BY_PILE, BY_ITEM = {}, {}
for i, g in ipairs(INGREDIENTS) do
	g.idx = i
	BY_PILE[g.pile] = g
	BY_ITEM[g.item] = g
end

local STAGES = { "stew", "beer", "stew", "beer", "chuck", "stew", "beer", "stew", "beer", "chuck", "treasure" }

local function inBox(pos, b)
	return pos.z == b.z and pos.x >= b.fromX and pos.x <= b.toX and pos.y >= b.fromY and pos.y <= b.toY
end

local function kv(player)
	return player:kv():scoped(ID):scoped("feast")
end

-- the running feast: { seq, tick, stage (index), endsAt, players = { [guid] = { name, hits, chuckHits } },
-- wish = { idx, untilTs, nextTs }, made, history = { idx... }, mobs = { [cid] = kind }, captured, delivered,
-- angry, beer, drinks, treasure, lootUntil }
ORCSOBERFEST_FEAST = ORCSOBERFEST_FEAST or { feast = nil, seq = 0 }
local F = ORCSOBERFEST_FEAST

local function players()
	local out = {}
	local f = F.feast
	if not f then
		return out
	end
	for guid, s in pairs(f.players) do
		local p = Player(s.name)
		if p and inBox(p:getPosition(), ARENA) then
			out[#out + 1] = p
		else
			f.players[guid] = nil
		end
	end
	return out
end

local function tell(text, kind)
	for _, p in ipairs(players()) do
		p:sendTextMessage(kind or MESSAGE_EVENT_ADVANCE, text)
	end
end

local function creature(cid)
	local c = cid and Creature(cid)
	if c and not c:isRemoved() then
		return c
	end
	return nil
end

local function cook()
	return creature(F.cookId)
end

local function cookSay(text)
	local c = cook()
	if c then
		c:say(text, TALKTYPE_MONSTER_YELL)
	end
end

local function spawn(name, pos)
	return Game.createMonster(name, pos, false, true)
end

local function placeChuck()
	if not creature(F.chuckId) then
		local m = spawn("King Chuck", P.chuck)
		F.chuckId = m and m:getId() or nil
	end
end

local function freeArenaPos(minFromPlayers, near, rMin, rMax)
	for _ = 1, 40 do
		local pos
		if near then
			pos = Position(near.x + math.random(-rMax, rMax), near.y + math.random(-rMax, rMax), near.z)
			if math.max(math.abs(pos.x - near.x), math.abs(pos.y - near.y)) < rMin then
				pos = nil
			end
		else
			pos = Position(math.random(ARENA.fromX + 2, ARENA.toX - 2), math.random(ARENA.fromY + 4, ARENA.toY - 4), ARENA.z)
		end
		local tile = pos and Tile(pos)
		if tile and tile:getGround() and not tile:getTopCreature() and not tile:hasProperty(CONST_PROP_BLOCKSOLID) and not tile:getItemById(TRAP) and not tile:getItemById(TRAP_ARMED) and not tile:hasFlag(TILESTATE_TELEPORT) then
			local ok = true
			for _, p in ipairs(players()) do
				if p:getPosition():getDistance(pos) < (minFromPlayers or 0) then
					ok = false
				end
			end
			if ok then
				return pos
			end
		end
	end
	return nil
end

-- the room's furniture: the cauldron, the ingredients, the wood, the barrel, King Chuck, the Orc Cook
local function furnish()
	local made = 0
	for i, id in ipairs(CAULDRON) do
		local pos = Position(P.cauldron.x + (i - 1) % 2, P.cauldron.y + math.floor((i - 1) / 2), P.cauldron.z)
		local tile = Tile(pos)
		if tile and not tile:getItemById(id) then
			Game.createItem(id, 1, pos)
			made = made + 1
		end
	end
	for _, g in ipairs(INGREDIENTS) do
		local tile = Tile(g.at)
		if tile and not tile:getItemById(g.pile) then
			Game.createItem(g.pile, 1, g.at)
			made = made + 1
		end
	end
	local tile = Tile(P.barrel)
	if tile and not tile:getItemById(BARREL) then
		Game.createItem(BARREL, 1, P.barrel)
		made = made + 1
	end
	placeChuck()
	if not cook() then
		local m = spawn("Orc Cook", P.cook)
		F.cookId = m and m:getId() or nil
	end
	log("feast: room furnished (%d items placed, chuck=%s cook=%s)", made, tostring(F.chuckId ~= nil), tostring(F.cookId ~= nil))
end

local function isCauldronPos(pos)
	return pos.z == P.cauldron.z and pos.x >= P.cauldron.x and pos.x <= P.cauldron.x + 1 and pos.y >= P.cauldron.y and pos.y <= P.cauldron.y + 1
end

local function removeIngredients(player)
	for _, g in ipairs(INGREDIENTS) do
		local n = player:getItemCount(g.item)
		if n > 0 then
			player:removeItem(g.item, n)
		end
	end
end

local function carriesIngredient(player)
	for _, g in ipairs(INGREDIENTS) do
		if player:getItemCount(g.item) > 0 then
			return g
		end
	end
	return nil
end

local function clearArenaFloor()
	for x = ARENA.fromX, ARENA.toX do
		for y = ARENA.fromY, ARENA.toY do
			local tile = Tile(Position(x, y, ARENA.z))
			if tile then
				for _, g in ipairs(INGREDIENTS) do
					local it = tile:getItemById(g.item)
					while it do
						it:remove()
						it = tile:getItemById(g.item)
					end
				end
				local trap = tile:getItemById(TRAP_ARMED) or tile:getItemById(TRAP_SPRUNG)
				if trap then
					trap:transform(TRAP)
				end
				local chest = tile:getItemById(32005) -- a broken treasure's corpse
				if chest then
					chest:remove()
				end
			end
		end
	end
end

local function removeMobs()
	local f = F.feast
	if not f then
		return
	end
	for cid in pairs(f.mobs) do
		local c = creature(cid)
		if c then
			c:remove()
		end
	end
	f.mobs = {}
	local a = creature(f.angry)
	if a then
		a:remove()
	end
	local b = creature(f.beer)
	if b then
		b:remove()
	end
	local t = creature(f.treasure)
	if t then
		t:remove()
	end
	f.angry, f.beer, f.treasure = nil, nil, nil
end

local function throwOut(player, why)
	removeIngredients(player)
	player:teleportTo(P.lobby)
	P.lobby:sendMagicEffect(CONST_ME_TELEPORT)
	if why then
		player:sendTextMessage(MESSAGE_EVENT_ADVANCE, why)
	end
end

-- O.onFeastChange(view), optional: called on every change of the feast (start, stage, wish, a use, a hit, the end)
-- with { on, seq, stage, kind, wish (the item the cook wants, 0 none), pileX/Y/Z (its heap), hits (the
-- participants' elemental + angry-king hits so far) }.
local function feastChanged()
	if not O.onFeastChange then
		return
	end
	local f = F.feast
	local v = { on = false, seq = F.seq or 0, stage = 0, kind = "", wish = 0, pileX = 0, pileY = 0, pileZ = 0, hits = 0 }
	if f then
		v.on = true
		v.stage = f.stage or 0
		v.hits = f.hits or 0
		v.kind = STAGES[f.stage] or ""
		local g = f.wish and INGREDIENTS[f.wish.idx]
		if g then
			v.wish, v.pileX, v.pileY, v.pileZ = g.item, g.at.x, g.at.y, g.at.z
		end
	end
	O.onFeastChange(v)
end

local function finish(result)
	local f = F.feast
	if not f then
		return
	end
	local names = {}
	for _, p in ipairs(players()) do
		names[#names + 1] = p:getName()
		throwOut(p, result == "won" and "The feast is over. King Chuck thanks you for the fine stew!" or "The feast is over. King Chuck is not amused.")
	end
	removeMobs()
	clearArenaFloor()
	F.feast = nil
	feastChanged()
	placeChuck()
	log("feast: over (%s), stage %d/%d, players %s", result, f.stage, #STAGES, #names > 0 and table.concat(names, ",") or "-")
end
O.feastFinish = finish

local function penalty(seconds, why)
	local f = F.feast
	f.endsAt = f.endsAt - seconds
	local left = math.max(0, f.endsAt - os.time())
	tell(string.format("%s The feast loses %d seconds (%d:%02d left).", why, seconds, math.floor(left / 60), left % 60), MESSAGE_FAILURE)
	log("feast: penalty %d s (%s), %d s left", seconds, why, left)
end

-- -----------------------------------------------------------------------------------------
-- The stages
-- -----------------------------------------------------------------------------------------
local enterStage

local function pickWish(f)
	if f.forceWish then
		local idx = f.forceWish
		f.forceWish = nil
		return idx
	end
	-- never the same ingredient twice in a row (the real limit: not five times in a row)
	local idx
	repeat
		idx = math.random(#INGREDIENTS)
	until idx ~= f.lastWish or #INGREDIENTS < 2
	return idx
end

local function newWish(f)
	local idx = pickWish(f)
	f.wish = { idx = idx, untilTs = os.time() + FT.wishSeconds }
	f.lastWish = idx
	cookSay(string.format("The King wants %s in his stew!", INGREDIENTS[idx].label))
	feastChanged()
	log("feast: the cook wants %s (%d), %d/%d", INGREDIENTS[idx].label, INGREDIENTS[idx].item, f.made, FT.stewNeed)
end

local function stewTick(f, now)
	if f.wish then
		if now >= f.wish.untilTs then
			f.wish = nil
			feastChanged()
			penalty(FT.wishPenalty, "Too slow! The King's stew is missing an ingredient.")
			f.nextWish = now + FT.wishGap
		end
	elseif not f.nextWish or now >= f.nextWish then
		newWish(f)
	end
end

local function spawnElementals(f)
	for _ = 1, FT.elementals do
		local pos = freeArenaPos(4)
		local m = pos and spawn("Rampaging Beer Elemental", pos)
		if m then
			f.mobs[m:getId()] = "elemental"
		end
	end
	f.captured, f.delivered = 0, 0
	tell("Rampaging beer elementals! Lure them onto the traps and herd the captured beers to the casks in the north-west.")
end

local function countMobs(f, kind)
	local n = 0
	for cid, k in pairs(f.mobs) do
		if not creature(cid) then
			f.mobs[cid] = nil
		elseif k == kind then
			n = n + 1
		end
	end
	return n
end

-- one hit on a participant: an elemental's costs time every FT.elementalHits, the angry king's throws out
local function hitPlayer(f, p, kind)
	local s = f.players[p:getGuid()]
	if not s then
		return
	end
	p:getPosition():sendMagicEffect(CONST_ME_DRAWBLOOD)
	f.hits = (f.hits or 0) + 1
	feastChanged()
	if kind == "elemental" then
		s.hits = s.hits + 1
		log("feast: an elemental hit %s (%d)", s.name, s.hits)
		if s.hits % FT.elementalHits == 0 then
			penalty(FT.elementalPenalty, string.format("%s was hit by the beer elementals too often!", s.name))
		end
	else
		s.chuckHits = s.chuckHits + 1
		log("feast: angry king chuck hit %s (%d)", s.name, s.chuckHits)
		if s.chuckHits >= FT.chuckHits then
			f.players[p:getGuid()] = nil
			throwOut(p, "King Chuck has had enough of you! You are thrown out of the feast.")
			log("feast: %s was thrown out by angry king chuck", s.name)
		else
			p:sendTextMessage(MESSAGE_FAILURE, "Ouch! Do not let the angry king hit you again.")
		end
	end
end

-- a creature next to a player hits them every FT.hitEvery seconds
local function hitsBy(f, c, kind)
	if f.noHits then
		return
	end
	local cpos = c:getPosition()
	for _, p in ipairs(players()) do
		local ppos = p:getPosition()
		if ppos.z == cpos.z and math.max(math.abs(ppos.x - cpos.x), math.abs(ppos.y - cpos.y)) <= 1 then
			hitPlayer(f, p, kind)
		end
	end
end

local function beerTick(f, now, hitNow)
	for cid, kind in pairs(f.mobs) do
		local c = creature(cid)
		if c and kind == "elemental" and hitNow then
			hitsBy(f, c, "elemental")
		elseif c and kind == "captured" and inBox(c:getPosition(), CASKS) then
			c:getPosition():sendMagicEffect(CONST_ME_POFF)
			c:remove()
			f.mobs[cid] = nil
			f.delivered = f.delivered + 1
			log("feast: a captured beer is back at the casks (%d/%d)", f.delivered, FT.elementals)
			tell(string.format("A captured beer is back with the casks (%d/%d).", f.delivered, FT.elementals))
		end
	end
	if f.delivered >= FT.elementals then
		enterStage(f.stage + 1)
	end
end

local function chuckTick(f, now, hitNow)
	local a = creature(f.angry)
	if not a then
		return
	end
	if hitNow then
		hitsBy(f, a, "chuck")
	end
	local b = creature(f.beer)
	if b and a:getPosition():getDistance(b:getPosition()) <= 1 and a:getPosition().z == b:getPosition().z then
		b:getPosition():sendMagicEffect(CONST_ME_HEARTS)
		b:remove()
		f.beer = nil
		f.drinks = f.drinks + 1
		a:say("*GLUG GLUG*", TALKTYPE_MONSTER_SAY)
		log("feast: king chuck drank a strong orger beer (%d/%d)", f.drinks, FT.drinks)
		if f.drinks >= FT.drinks then
			a:getPosition():sendMagicEffect(CONST_ME_POFF)
			a:remove()
			f.angry = nil
			placeChuck()
			tell("King Chuck calms down and goes back to his place.")
			enterStage(f.stage + 1)
		end
	end
end

enterStage = function(n)
	local f = F.feast
	if not f then
		return
	end
	f.stage = n
	local kind = STAGES[n]
	f.made, f.wish, f.nextWish = 0, nil, os.time() + FT.wishGap
	log("feast: stage %d %s", n, kind or "?")
	feastChanged()
	if kind == "stew" then
		tell("Stew time! Listen to the Orc Cook and bring what the King wants to the cauldron.")
	elseif kind == "beer" then
		spawnElementals(f)
	elseif kind == "chuck" then
		local c = creature(F.chuckId)
		local pos = c and c:getPosition() or P.chuck
		if c then
			c:remove()
		end
		F.chuckId = nil
		local a = spawn("Angry King Chuck", pos)
		f.angry = a and a:getId() or nil
		f.drinks = 0
		if a then
			a:say("WHO MESSED WITH MY CAULDRON?", TALKTYPE_MONSTER_YELL)
		end
		tell("King Chuck is angry! Use the barrel by the Orc Cook and lure him to the strong orger beer.")
	elseif kind == "treasure" then
		local t = spawn("Orger Treasure", P.treasure) or spawn("Orger Treasure", freeArenaPos(0, P.treasure, 1, 2) or P.treasure)
		f.treasure = t and t:getId() or nil
		for _, p in ipairs(players()) do
			if O.feastReward then
				O.feastReward(p)
			end
			if O.welcomeMark then
				O.welcomeMark(p, "chuck")
			end
		end
		tell("King Chuck is pleased! An orger treasure appears south of the cauldron. Break it open!")
		log("feast: the orger treasure appeared (%s)", tostring(f.treasure ~= nil))
	end
end

local function tick(seq)
	local f = F.feast
	if not f or f.seq ~= seq then
		return
	end
	f.tick = f.tick + 1
	local now = os.time()
	if #players() == 0 then
		finish("abandoned")
		return
	end
	if f.lootUntil then
		if now >= f.lootUntil then
			finish("won")
		else
			addEvent(tick, FT.tickMs, seq)
		end
		return
	end
	if now >= f.endsAt then
		finish("time")
		return
	end
	local hitNow = f.tick % math.floor(FT.hitEvery * 1000 / FT.tickMs) == 0
	local kind = STAGES[f.stage]
	if kind == "stew" then
		stewTick(f, now)
	elseif kind == "beer" then
		beerTick(f, now, hitNow)
	elseif kind == "chuck" then
		chuckTick(f, now, hitNow)
	end
	if F.feast and F.feast.seq == seq then
		addEvent(tick, FT.tickMs, seq)
	end
end

local function start(list)
	F.seq = F.seq + 1
	clearArenaFloor()
	local now = os.time()
	local f = { seq = F.seq, tick = 0, stage = 0, endsAt = now + FT.seconds, players = {}, mobs = {}, made = 0, captured = 0, delivered = 0, drinks = 0 }
	F.feast = f
	local names = {}
	for _, p in ipairs(list) do
		f.players[p:getGuid()] = { name = p:getName(), hits = 0, chuckHits = 0 }
		names[#names + 1] = p:getName()
		local k = kv(p)
		local n = tonumber(k:get("count")) or 0
		local last = tonumber(k:get("last")) or 0
		if n >= FT.perDay and now - last >= FT.dayCooldown then
			n = 0
		end
		k:set("count", n + 1)
		k:set("last", now)
		removeIngredients(p)
		p:teleportTo(P.arrive)
		p:sendTextMessage(MESSAGE_EVENT_ADVANCE, string.format("Welcome to King Chuck's feast! You have %d minutes to satisfy the King.", FT.seconds / 60))
	end
	P.arrive:sendMagicEffect(CONST_ME_TELEPORT)
	furnish()
	log("feast: started with %d players (%s)", #list, table.concat(names, ","))
	enterStage(1)
	addEvent(tick, FT.tickMs, f.seq)
end

-- cooldown left for a player (seconds), and why
local function cooldownOf(player)
	local k = kv(player)
	local now = os.time()
	local n = tonumber(k:get("count")) or 0
	local last = tonumber(k:get("last")) or 0
	if n >= FT.perDay and now - last < FT.dayCooldown then
		return last + FT.dayCooldown - now, "day"
	end
	if now - last < FT.hourCooldown then
		return last + FT.hourCooldown - now, "hour"
	end
	return 0
end

-- -----------------------------------------------------------------------------------------
-- The lever
-- -----------------------------------------------------------------------------------------
local function leverBack(pos)
	local tile = Tile(pos)
	local item = tile and tile:getItemById(LEVER_DOWN)
	if item then
		item:transform(LEVER_UP)
	end
end

local lever = Action()

function lever.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local id = item:getId()
	if (id ~= LEVER_UP and id ~= LEVER_DOWN) or not O.mapLoaded() then
		return false
	end
	if not inBox(player:getPosition(), LOBBY) then
		return false
	end
	if F.feast then
		player:sendTextMessage(MESSAGE_FAILURE, "King Chuck is already feasting with others. Wait until they are done.")
		log("feast: %s at the lever: a feast is running", player:getName())
		return true
	end
	local wait, why = cooldownOf(player)
	if wait > 0 then
		local h, m = math.floor(wait / 3600), math.ceil((wait % 3600) / 60)
		player:sendTextMessage(MESSAGE_FAILURE, string.format("King Chuck does not want to see you yet. Come back in %s%d minute%s.", h > 0 and (h .. " hour" .. (h == 1 and "" or "s") .. " and ") or "", m, m == 1 and "" or "s"))
		log("feast: %s at the lever: cooldown (%s) %d s", player:getName(), why, wait)
		return true
	end
	local ready = { player }
	for _, c in ipairs(Game.getSpectators(Position(33767, 31112, 10), false, true, 9, 9, 8, 8)) do
		local p = c:getPlayer()
		if p and p ~= player and inBox(p:getPosition(), LOBBY) then
			if cooldownOf(p) > 0 then
				p:sendTextMessage(MESSAGE_FAILURE, "King Chuck does not want to see you yet.")
			else
				ready[#ready + 1] = p
			end
		end
	end
	table.sort(ready, function(a, b)
		if a == player or b == player then
			return a == player
		end
		return a:getGuid() < b:getGuid()
	end)
	while #ready > FT.maxPlayers do
		table.remove(ready)
	end
	if id == LEVER_UP then
		item:transform(LEVER_DOWN)
		addEvent(leverBack, 2000, Position(toPosition.x, toPosition.y, toPosition.z))
	end
	start(ready)
	return true
end

lever:position(P.lever)
lever:register()

-- -----------------------------------------------------------------------------------------
-- The tables (take an ingredient) and the cauldron (use it there)
-- -----------------------------------------------------------------------------------------
local pile = Action()

function pile.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local g = BY_PILE[item:getId()]
	local f = F.feast
	if not g or not f or not f.players[player:getGuid()] then
		player:sendTextMessage(MESSAGE_FAILURE, "This belongs to King Chuck's kitchen.")
		return true
	end
	local held = carriesIngredient(player)
	if held then
		player:sendTextMessage(MESSAGE_FAILURE, "You can only carry one ingredient at a time.")
		log("feast: %s already carries %d", player:getName(), held.item)
		return true
	end
	player:addItem(g.item, 1)
	log("feast: %s took %d", player:getName(), g.item)
	return true
end

for _, g in ipairs(INGREDIENTS) do
	pile:id(g.pile)
end
pile:register()

local ingredient = Action()

function ingredient.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local g = BY_ITEM[item:getId()]
	local f = F.feast
	if not g or not toPosition or not isCauldronPos(toPosition) then
		return false
	end
	if not f or not f.players[player:getGuid()] or STAGES[f.stage] ~= "stew" then
		player:sendTextMessage(MESSAGE_FAILURE, "The Orc Cook does not want anything right now.")
		return true
	end
	item:remove(1)
	P.cauldron:sendMagicEffect(CONST_ME_HITBYPOISON)
	if not f.wish then
		penalty(FT.wishPenalty, "Nobody asked for that! The stew is spoiled a little.")
		log("feast: %s added %d with no wish", player:getName(), g.item)
		return true
	end
	if f.wish.idx ~= g.idx then
		log("feast: %s added %d, the cook wanted %d", player:getName(), g.item, INGREDIENTS[f.wish.idx].item)
		f.wish = nil
		f.nextWish = os.time() + FT.wishGap
		feastChanged()
		penalty(FT.wishPenalty, "Wrong ingredient! The King is not pleased.")
		return true
	end
	f.wish = nil
	f.made = f.made + 1
	feastChanged()
	f.nextWish = os.time() + FT.wishGap
	cookSay("Good! Good!")
	log("feast: %s added %d, right (%d/%d)", player:getName(), g.item, f.made, FT.stewNeed)
	if f.made >= FT.stewNeed then
		enterStage(f.stage + 1)
	end
	return true
end

for _, g in ipairs(INGREDIENTS) do
	ingredient:id(g.item)
end
ingredient:register()

-- -----------------------------------------------------------------------------------------
-- The traps
-- -----------------------------------------------------------------------------------------
local function trapBack(pos, fromId)
	local tile = Tile(pos)
	local it = tile and tile:getItemById(fromId)
	if it then
		it:transform(TRAP)
	end
end

local trapUse = Action()

function trapUse.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if item:getId() ~= TRAP or not inBox(toPosition, ARENA) then
		return false
	end
	local f = F.feast
	if not f or not f.players[player:getGuid()] then
		return false
	end
	item:transform(TRAP_ARMED)
	addEvent(trapBack, FT.trapSeconds * 1000, Position(toPosition.x, toPosition.y, toPosition.z), TRAP_ARMED)
	log("feast: %s armed the trap at %d,%d", player:getName(), toPosition.x, toPosition.y)
	return true
end

trapUse:id(TRAP)
trapUse:register()

local trapStep = MoveEvent()

function trapStep.onStepIn(creature, item, position, fromPosition)
	if not inBox(position, ARENA) then
		return true
	end
	local f = F.feast
	if creature:isPlayer() then
		item:transform(TRAP)
		log("feast: %s stepped on an armed trap: disarmed", creature:getName())
		return true
	end
	if not f or f.mobs[creature:getId()] ~= "elemental" then
		return true
	end
	f.mobs[creature:getId()] = nil
	creature:remove()
	item:transform(TRAP_SPRUNG)
	addEvent(trapBack, 2000, Position(position.x, position.y, position.z), TRAP_SPRUNG)
	position:sendMagicEffect(CONST_ME_GROUNDSHAKER)
	local m = spawn("Captured Beer", position)
	if m then
		f.mobs[m:getId()] = "captured"
	end
	f.captured = f.captured + 1
	log("feast: an elemental was trapped at %d,%d (%d/%d)", position.x, position.y, f.captured, FT.elementals)
	return true
end

trapStep:type("stepin")
trapStep:id(TRAP_ARMED)
trapStep:register()

-- -----------------------------------------------------------------------------------------
-- The beer barrel by the Orc Cook
-- -----------------------------------------------------------------------------------------
local barrel = Action()

function barrel.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local f = F.feast
	if not f or not f.players[player:getGuid()] or STAGES[f.stage] ~= "chuck" then
		player:sendTextMessage(MESSAGE_FAILURE, "This strong orger beer is for the King only.")
		return true
	end
	if creature(f.beer) then
		player:sendTextMessage(MESSAGE_FAILURE, "There is already a strong orger beer waiting for the King.")
		return true
	end
	local pos = freeArenaPos(0, P.cauldron, 2, 4)
	local m = pos and spawn("Strong Orger Beer", pos)
	if m then
		f.beer = m:getId()
		pos:sendMagicEffect(CONST_ME_TELEPORT)
		log("feast: %s rolled out a strong orger beer to %d,%d", player:getName(), pos.x, pos.y)
	end
	return true
end

barrel:id(BARREL)
barrel:register()

-- -----------------------------------------------------------------------------------------
-- The Orger Treasure: 100 points to everyone who damaged it
-- -----------------------------------------------------------------------------------------
local treasureDeath = CreatureEvent("OrcsoberfestTreasureDeath")

function treasureDeath.onDeath(creature, corpse, killer, mostDamageKiller)
	local f = F.feast
	if not f or creature:getId() ~= f.treasure then
		return true
	end
	f.treasure = nil
	local names = {}
	for cid in pairs(creature:getDamageMap()) do
		local p = Player(cid)
		if p and f.players[p:getGuid()] then
			O.addPoints(p, FT.treasurePoints, "orger treasure")
			names[#names + 1] = p:getName()
		end
	end
	f.lootUntil = os.time() + FT.lootSeconds
	tell(string.format("The orger treasure is broken! You have %d seconds to take the loot.", FT.lootSeconds))
	log("feast: the orger treasure was destroyed by %s", #names > 0 and table.concat(names, ",") or "nobody")
	return true
end

treasureDeath:register()

-- -----------------------------------------------------------------------------------------
-- The teleports: the arena's (leave the feast), the lever room's (back to the Feeding Grounds), the way in
-- (O.feastLobby, used by the Feeding Grounds teleport)
-- -----------------------------------------------------------------------------------------
function O.feastLobby(player)
	player:teleportTo(P.lobby)
	P.lobby:sendMagicEffect(CONST_ME_TELEPORT)
	log("feast: %s entered the lever room", player:getName())
end

local arenaExit = MoveEvent()

function arenaExit.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() then
		return true
	end
	local f = F.feast
	if f then
		f.players[player:getGuid()] = nil
	end
	throwOut(player, nil)
	log("feast: %s left the arena", player:getName())
	return true
end

arenaExit:type("stepin")
arenaExit:position(P.arenaExit)
arenaExit:register()

local lobbyExit = MoveEvent()

function lobbyExit.onStepIn(creature, item, position, fromPosition)
	local player = creature:getPlayer()
	if not player or not O.mapLoaded() then
		return true
	end
	local to = O.feedingFeastReturn and O.feedingFeastReturn() or O.POS.arrival
	player:teleportTo(to)
	to:sendMagicEffect(CONST_ME_TELEPORT)
	log("feast: %s left the lever room", player:getName())
	return true
end

lobbyExit:type("stepin")
lobbyExit:position(P.lobbyExit)
lobbyExit:register()

-- -----------------------------------------------------------------------------------------
-- Login in the arena without a feast -> the lever room
-- -----------------------------------------------------------------------------------------
local login = CreatureEvent("OrcsoberfestFeastLogin")

function login.onLogin(player)
	if not O.mapLoaded() then
		return true
	end
	if inBox(player:getPosition(), ARENA) and not (F.feast and F.feast.players[player:getGuid()]) then
		removeIngredients(player)
		player:teleportTo(P.lobby)
		log("feast: %s logged in in the arena: moved to the lever room", player:getName())
	end
	return true
end

login:register()

local prevLoaded = O.onIslandLoaded
function O.onIslandLoaded()
	if prevLoaded then
		prevLoaded()
	end
	furnish()
end

local prevClosed = O.onIslandClosed
function O.onIslandClosed()
	if prevClosed then
		prevClosed()
	end
	finish("island closed")
end

AnnualEvents.internals = AnnualEvents.internals or {}
AnnualEvents.internals.orcsoberfest = AnnualEvents.internals.orcsoberfest or {}
AnnualEvents.internals.orcsoberfest.feast = {
	TRAP_ARMED = TRAP_ARMED,
	FT = FT,
	ARENA = ARENA,
	INGREDIENTS = INGREDIENTS,
	BY_ITEM = BY_ITEM,
	STAGES = STAGES,
	kv = kv,
	F = F,
	creature = creature,
	placeChuck = placeChuck,
	furnish = furnish,
	removeMobs = removeMobs,
	finish = finish,
	enterStage = enterStage,
	countMobs = countMobs,
	hitPlayer = hitPlayer,
	cooldownOf = cooldownOf,
}
