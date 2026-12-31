-- The giant cake and the five extraction machines of "A Piece of Cake", placed at startup: the map has neither the
-- Liberty Bay machine nor the action ids of the extraction spots. Applied in every world configuration mode.
-- [item id] = { itemPos = positions, removeItemId = map items it replaces }
local mapItems = {
	-- Missing Giant Cake
	[12085] = {
		itemPos = { { x = 33318, y = 32069, z = 7 } },
	},
	-- Extraction Machine - Liberty Bay (A Piece of Cake Quest)
	[5307] = {
		itemPos = {
			{ x = 32372, y = 32799, z = 7 },
			{ x = 32379, y = 32799, z = 7 },
			{ x = 32372, y = 32803, z = 7 },
			{ x = 32379, y = 32803, z = 7 },
		},
		removeItemId = 3639,
	},
	[2162] = {
		itemPos = {
			{ x = 32373, y = 32799, z = 7 },
			{ x = 32374, y = 32799, z = 7 },
			{ x = 32375, y = 32799, z = 7 },
			{ x = 32376, y = 32799, z = 7 },
			{ x = 32377, y = 32799, z = 7 },
			{ x = 32378, y = 32799, z = 7 },
		},
	},
	[429] = {
		itemPos = {
			{ x = 32373, y = 32800, z = 7 },
			{ x = 32374, y = 32800, z = 7 },
			{ x = 32375, y = 32800, z = 7 },
			{ x = 32376, y = 32800, z = 7 },
			{ x = 32377, y = 32800, z = 7 },
			{ x = 32378, y = 32800, z = 7 },
			{ x = 32373, y = 32801, z = 7 },
			{ x = 32378, y = 32801, z = 7 },
			{ x = 32373, y = 32802, z = 7 },
			{ x = 32378, y = 32802, z = 7 },
			{ x = 32373, y = 32803, z = 7 },
			{ x = 32374, y = 32803, z = 7 },
			{ x = 32375, y = 32803, z = 7 },
			{ x = 32376, y = 32803, z = 7 },
			{ x = 32377, y = 32803, z = 7 },
			{ x = 32378, y = 32803, z = 7 },
		},
		removeItemId = { 1855, 3888, 6217, 6218, 21935 },
	},
	[4971] = {
		itemPos = {
			{ x = 32374, y = 32801, z = 7 },
			{ x = 32375, y = 32801, z = 7 },
			{ x = 32376, y = 32801, z = 7 },
			{ x = 32374, y = 32802, z = 7 },
			{ x = 32375, y = 32802, z = 7 },
			{ x = 32376, y = 32802, z = 7 },
		},
		removeItemId = { 1855, 1856, 1865 },
	},
	[8886] = {
		itemPos = {
			{ x = 32377, y = 32801, z = 7 },
			{ x = 32377, y = 32802, z = 7 },
		},
		removeItemId = 3654,
	},
	[846] = {
		itemPos = {
			{ x = 32373, y = 32800, z = 7 },
			{ x = 32377, y = 32800, z = 7 },
		},
	},
	[847] = {
		itemPos = {
			{ x = 32374, y = 32800, z = 7 },
			{ x = 32378, y = 32800, z = 7 },
		},
	},
	[5468] = {
		itemPos = {
			{ x = 32375, y = 32800, z = 7 },
			{ x = 32376, y = 32800, z = 7 },
		},
	},
	[11814] = {
		itemPos = {
			{ x = 32373, y = 32803, z = 7 },
			{ x = 32378, y = 32803, z = 7 },
		},
	},
	[2342] = {
		itemPos = {
			{ x = 32374, y = 32803, z = 7 },
			{ x = 32377, y = 32803, z = 7 },
		},
	},
	[1722] = {
		itemPos = {
			{ x = 32374, y = 32803, z = 7 },
			{ x = 32377, y = 32803, z = 7 },
		},
	},
	[8971] = {
		itemPos = {
			{ x = 32374, y = 32803, z = 7 },
			{ x = 32377, y = 32803, z = 7 },
		},
	},
	[5469] = {
		itemPos = {
			{ x = 32375, y = 32803, z = 7 },
			{ x = 32376, y = 32803, z = 7 },
		},
	},
	[2163] = {
		itemPos = {
			{ x = 32373, y = 32804, z = 7 },
			{ x = 32374, y = 32804, z = 7 },
			{ x = 32375, y = 32804, z = 7 },
			{ x = 32376, y = 32804, z = 7 },
			{ x = 32377, y = 32804, z = 7 },
			{ x = 32378, y = 32804, z = 7 },
		},
		removeItemId = 3889,
	},
}

-- [action id] = positions of the extraction spots (see CakeQuest.ActionIds.ExtractionSpot)
local EXTRACTION_SPOT_ITEM = 8886
local extractionSpots = {
	-- Carlin
	[43910] = {
		{ x = 32346, y = 31822, z = 7 },
		{ x = 32346, y = 31823, z = 7 },
	},
	-- Thais
	[43911] = {
		{ x = 32350, y = 32275, z = 7 },
		{ x = 32350, y = 32276, z = 7 },
	},
	-- Edron
	[43912] = {
		{ x = 33251, y = 31802, z = 7 },
		{ x = 33251, y = 31803, z = 7 },
	},
	-- Darashia
	[43913] = {
		{ x = 33191, y = 32397, z = 7 },
		{ x = 33191, y = 32398, z = 7 },
	},
	-- Liberty Bay
	[43914] = {
		{ x = 32377, y = 32801, z = 7 },
		{ x = 32377, y = 32802, z = 7 },
	},
}

local function placeMapItem(itemId, position, removeItemId)
	local tile = Tile(position)
	if not tile then
		return
	end

	if removeItemId then
		for _, removeId in ipairs(type(removeItemId) == "table" and removeItemId or { removeItemId }) do
			local toRemove = tile:getItemById(removeId)
			if toRemove then
				toRemove:remove()
			end
		end
	end

	if not tile:getItemById(itemId) then
		Game.createItem(itemId, 1, position)
	end
end

local extractionMachines = GlobalEvent("CakeQuestExtractionMachines")

function extractionMachines.onStartup()
	for itemId, value in pairs(mapItems) do
		for _, position in ipairs(value.itemPos) do
			placeMapItem(itemId, position, value.removeItemId)
		end
	end

	for actionId, positions in pairs(extractionSpots) do
		for _, position in ipairs(positions) do
			local tile = Tile(position)
			local item = tile and tile:getItemById(EXTRACTION_SPOT_ITEM)
			if item then
				item:setAttribute(ITEM_ATTRIBUTE_ACTIONID, actionId)
			else
				logger.warn("[A Piece of Cake] No extraction spot (item {}) at {}", EXTRACTION_SPOT_ITEM, Position(position):toString())
			end
		end
	end
end

extractionMachines:register()
