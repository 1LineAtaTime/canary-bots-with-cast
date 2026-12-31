--[[
	Rathleton Magistrate voting (Rathleton Quest).

	Players spend the voting rights they earn with the Oramond tasks at Marvin. Every PERIOD_DAYS days,
	at the server save, the most voted option of each topic takes over until the next count:
	- shortcut: which hunting ground gets the slime slide back to the Rathleton depot;
	- dungeon: which creatures fill the dungeon behind the Magistrate slime slide;
	- boss: which boss Flora lets you fight;
	- raid: which factory raid the citizens asked for (recorded and announced).

	The tallies, the open period and the standing results live in the global KV scope
	"oramond-voting"; a player's rights, votes cast and rank use the existing quest storages.

	OramondVoting.onBeforeCount(period), optional: called right before the votes of a period are
	counted, so that votes that are still due reach its tally.
]]

OramondVoting = {
	-- A counting day: the first Monday after a Tibiadrome rotation (2021-07-14). Counts happen at the
	-- server save of this date and of every PERIOD_DAYS days before and after it.
	ANCHOR_DATE = { year = 2021, month = 7, day = 19 },
	PERIOD_DAYS = 14,

	RESULT_PREFIX = "The citizens of Rathleton voted for ",

	-- Votes cast needed for each rank; rank n unlocks the topics with that rank.
	ranks = {
		{ name = "commoner", votes = 50, achievement = "Rathleton Commoner" },
		{ name = "inhabitant", votes = 150, achievement = "Rathleton Inhabitant" },
		{ name = "citizen", votes = 300, achievement = "Rathleton Citizen" },
		{ name = "squire", votes = 500, achievement = "Rathleton Squire" },
	},

	topicOrder = { "shortcut", "dungeon", "boss", "raid" },

	topics = {
		shortcut = {
			rank = 0,
			keywords = { "shortcut", "shortcuts" },
			default = "catacombs",
			intro = "Well, in the topic shortcut you have the possibility to vote for shortcuts back from the {minotaur}s, {fungi} or {catacomb}s.",
			options = {
				{ id = "minotaurs", keywords = { "minotaur", "minotaurs" }, name = "the shortcut to the minotaurs", result = "the shortcut back from the minotaurs" },
				{ id = "fungi", keywords = { "fungi", "fungus" }, name = "the shortcut to the fungi", result = "the shortcut back from the fungi" },
				{ id = "catacombs", keywords = { "catacomb", "catacombs" }, name = "the shortcut to the catacombs", result = "the shortcut back from the catacombs" },
			},
		},
		dungeon = {
			rank = 1,
			keywords = { "dungeon", "dungeons" },
			default = "wrath",
			intro = "Well, the dungeon you have the possibility to vote for can be full of {golem}s, {minotaur}s or the {wrath} of evil.",
			options = {
				{ id = "golems", keywords = { "golem", "golems" }, name = "the golems", result = "the golems in the dungeon" },
				{ id = "minotaurs", keywords = { "minotaur", "minotaurs" }, name = "the minotaurs", result = "the minotaurs in the dungeon" },
				{ id = "wrath", keywords = { "wrath" }, name = "the wrath of evil", result = "the wrath of evil in the dungeon" },
			},
		},
		boss = {
			rank = 2,
			keywords = { "boss", "bosses" },
			default = "gloothfairy",
			intro = "Well, in this topic you have the possibility to vote for bosses: the furious moohtant {Bullwark}, the poisonous {Lisa} or the mighty {Glooth Fairy}.",
			options = {
				{ id = "bullwark", keywords = { "bullwark" }, name = "Bullwark", result = "Bullwark" },
				{ id = "lisa", keywords = { "lisa" }, name = "Lisa", result = "Lisa" },
				{ id = "gloothfairy", keywords = { "fairy" }, name = "the Glooth Fairy", result = "the Glooth Fairy" },
			},
		},
		raid = {
			rank = 3,
			keywords = { "raid", "raids" },
			default = "minotaurs",
			intro = "Well in the topic raid you have the possibility to vote for {minotaurs}, {mechanical creatures} or {wild life}.",
			options = {
				{ id = "minotaurs", keywords = { "minotaur", "minotaurs" }, name = "minotaurs", result = "the minotaur raids" },
				{ id = "mechanical", keywords = { "mechanical" }, name = "mechanical creatures", result = "the mechanical creatures raids" },
				{ id = "wildlife", keywords = { "wild" }, name = "wild life", result = "the wild life creatures raids" },
			},
		},
	},

	-- Shortcut slime slides; only the voted one is there and works.
	SHORTCUT_SLIDE_ID = 21046,
	SHORTCUT_DESTINATION = Position(33631, 31892, 7), -- Rathleton depot
	shortcutSlides = {
		minotaurs = Position(33703, 31939, 6),
		fungi = Position(33664, 31937, 11),
		catacombs = Position(33392, 32086, 10),
	},

	-- Where the Magistrate slime slide leads, per dungeon result.
	dungeonEntrances = {
		golems = Position(31061, 32605, 9),
		minotaurs = Position(31254, 32604, 9),
		wrath = Position(33459, 31715, 9),
	},
	DUNGEON_VOTES_NEEDED = 50,
}

local function store()
	return kv.scoped("oramond-voting")
end

local function findOption(topic, optionId)
	for _, option in ipairs(topic.options) do
		if option.id == optionId then
			return option
		end
	end
	return nil
end

--- Calendar day number of a date (DST-safe: built at noon).
local function dayNumber(date)
	return math.floor(os.time({ year = date.year, month = date.month, day = date.day, hour = 12 }) / 86400 + 0.5)
end

--- Index of the voting period a moment belongs to. A period starts at the server save of a counting day.
---@param timestamp number|nil default: now
---@return number
function OramondVoting.periodOf(timestamp)
	local gameDay = os.date("*t", GetLastServerSave(timestamp))
	local days = dayNumber(gameDay) - dayNumber(OramondVoting.ANCHOR_DATE)
	return math.floor(days / OramondVoting.PERIOD_DAYS)
end

--- Timestamp of the server save that ends a period (its count).
---@param period number|nil default: the current period
---@return number
function OramondVoting.nextCount(period)
	local anchor = OramondVoting.ANCHOR_DATE
	local hour, minute = configManager.getString(configKeys.GLOBAL_SERVER_SAVE_TIME):match("^(%d+):(%d+)")
	local startDay = ((period or OramondVoting.periodOf()) + 1) * OramondVoting.PERIOD_DAYS
	return os.time({ year = anchor.year, month = anchor.month, day = anchor.day + startDay, hour = tonumber(hour) or 0, min = tonumber(minute) or 0 })
end

---@param topicId string
---@return table|nil
function OramondVoting.getTopic(topicId)
	return OramondVoting.topics[topicId]
end

--- The option that won the last count of a topic (or the topic's default).
---@param topicId string
---@return string|nil optionId
function OramondVoting.getResult(topicId)
	local topic = OramondVoting.topics[topicId]
	if not topic then
		return nil
	end
	local result = store():scoped("result"):get(topicId)
	if result and findOption(topic, result) then
		return result
	end
	return topic.default
end

---@param topicId string
---@return string line shown on the board and said by Marvin
function OramondVoting.resultLine(topicId)
	local topic = OramondVoting.topics[topicId]
	local option = findOption(topic, OramondVoting.getResult(topicId))
	return OramondVoting.RESULT_PREFIX .. option.result .. "."
end

---@param topicId string
---@param optionId string
---@return number votes cast on it in the open period
function OramondVoting.getVotes(topicId, optionId)
	return store():scoped("tally"):scoped(topicId):get(optionId) or 0
end

--- Adds votes to the tally of the open period.
---@return boolean false when there is no such topic or option
function OramondVoting.addVotes(topicId, optionId, amount)
	local topic = OramondVoting.topics[topicId]
	if not topic or not findOption(topic, optionId) then
		return false
	end
	store():scoped("tally"):scoped(topicId):set(optionId, OramondVoting.getVotes(topicId, optionId) + amount)
	return true
end

--- Puts the standing results into the world: only the voted shortcut slide is there.
function OramondVoting.apply()
	local shortcut = OramondVoting.getResult("shortcut")
	for optionId, position in pairs(OramondVoting.shortcutSlides) do
		local tile = Tile(position)
		if tile then
			local slide = tile:getItemById(OramondVoting.SHORTCUT_SLIDE_ID)
			if optionId == shortcut and not slide then
				Game.createItem(OramondVoting.SHORTCUT_SLIDE_ID, 1, position)
			elseif optionId ~= shortcut and slide then
				slide:remove()
			elseif slide then
				-- The map's own slide in the catacombs has an action id with a fixed destination of its own.
				slide:removeAttribute(ITEM_ATTRIBUTE_ACTIONID)
			end
		end
	end
end

--- Winner of a finished period: the most voted option. Without votes, or when the standing result is
--- among the leaders, the standing result stays; otherwise the first leader in option order.
local function countTopic(topicId)
	local topic = OramondVoting.topics[topicId]
	local standing = OramondVoting.getResult(topicId)
	local best, leaders = 0, {}
	for _, option in ipairs(topic.options) do
		local votes = OramondVoting.getVotes(topicId, option.id)
		if votes > best then
			best, leaders = votes, { option.id }
		elseif votes == best and votes > 0 then
			leaders[#leaders + 1] = option.id
		end
	end
	if best == 0 or table.contains(leaders, standing) then
		return standing, best
	end
	return leaders[1], best
end

--- Counts the votes once a new period has begun (call at startup and after every server save).
---@param force boolean|nil count now even if the period has not ended
---@return boolean counted
function OramondVoting.update(force)
	local kvStore = store()
	local current = OramondVoting.periodOf()
	local open = kvStore:get("period")
	if not open then
		kvStore:set("period", current)
		return false
	end
	if open >= current and not force then
		return false
	end
	if OramondVoting.onBeforeCount then
		OramondVoting.onBeforeCount(open)
	end

	local tally = kvStore:scoped("tally")
	for _, topicId in ipairs(OramondVoting.topicOrder) do
		local winner, votes = countTopic(topicId)
		kvStore:scoped("result"):set(topicId, winner)
		for _, option in ipairs(OramondVoting.topics[topicId].options) do
			tally:scoped(topicId):remove(option.id)
		end
		logger.info("[OramondVoting] period {} counted: {} -> {} ({} votes)", open, topicId, winner, votes)
	end
	kvStore:set("period", math.max(current, open))
	OramondVoting.apply()
	return true
end

---@param player Player
---@return number unspent voting rights
function OramondVoting.getVotingRights(player)
	return math.max(0, player:getStorageValue(Storage.Quest.U10_50.OramondQuest.VotingPoints))
end

---@param player Player
---@return number votes the player has cast so far
function OramondVoting.getVotesCast(player)
	return math.max(0, player:getStorageValue(Storage.HeroRathleton.VotesCasted))
end

---@param player Player
---@return number rank (0 = none, see OramondVoting.ranks)
function OramondVoting.getRank(player)
	return math.max(0, player:getStorageValue(Storage.HeroRathleton.Rank))
end

--- Spends voting rights without casting them (e.g. Flora's fee).
---@return boolean
function OramondVoting.spendVotingRights(player, amount)
	local rights = OramondVoting.getVotingRights(player)
	if amount < 1 or rights < amount then
		return false
	end
	player:setStorageValue(Storage.Quest.U10_50.OramondQuest.VotingPoints, rights - amount)
	return true
end

--- Casts votes on an option of a topic the player's rank allows.
---@return boolean
function OramondVoting.castVotes(player, topicId, optionId, amount)
	local topic = OramondVoting.topics[topicId]
	if not topic or not findOption(topic, optionId) or OramondVoting.getRank(player) < topic.rank then
		return false
	end
	OramondVoting.update()
	if not OramondVoting.spendVotingRights(player, amount) then
		return false
	end
	player:setStorageValue(Storage.HeroRathleton.VotesCasted, OramondVoting.getVotesCast(player) + amount)
	return OramondVoting.addVotes(topicId, optionId, amount)
end

---@return table|nil the next rank if the player has cast enough votes for it
function OramondVoting.nextPromotion(player)
	local nextRank = OramondVoting.ranks[OramondVoting.getRank(player) + 1]
	if nextRank and OramondVoting.getVotesCast(player) >= nextRank.votes then
		return nextRank
	end
	return nil
end

---@return table|nil the rank the player was promoted to
function OramondVoting.promote(player)
	local nextRank = OramondVoting.nextPromotion(player)
	if not nextRank then
		return nil
	end
	player:setStorageValue(Storage.HeroRathleton.Rank, OramondVoting.getRank(player) + 1)
	player:addAchievement(nextRank.achievement)
	return nextRank
end

--- Topics the player may vote on, in Marvin's order.
---@return table topicIds
function OramondVoting.availableTopics(player)
	local rank = OramondVoting.getRank(player)
	local list = {}
	for _, topicId in ipairs(OramondVoting.topicOrder) do
		if OramondVoting.topics[topicId].rank <= rank then
			list[#list + 1] = topicId
		end
	end
	return list
end

--- Finds a topic or option keyword in a message.
function OramondVoting.matchTopic(message)
	for _, topicId in ipairs(OramondVoting.topicOrder) do
		for _, keyword in ipairs(OramondVoting.topics[topicId].keywords) do
			if MsgContains(message, keyword) then
				return topicId
			end
		end
	end
	return nil
end

function OramondVoting.matchOption(topicId, message)
	for _, option in ipairs(OramondVoting.topics[topicId].options) do
		for _, keyword in ipairs(option.keywords) do
			if MsgContains(message, keyword) then
				return option
			end
		end
	end
	return nil
end
