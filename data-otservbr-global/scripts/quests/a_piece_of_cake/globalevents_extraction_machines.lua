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
	-- glowing dirt
	[48060] = {
		itemId = 23154,
		itemPos = { { x = 33183, y = 31641, z = 8 } },
	},
	-- glowing dirt
	[48061] = {
		itemId = 23154,
		itemPos = { { x = 32015, y = 31357, z = 11 } },
	},
	-- glowing dirt
	[48062] = {
		itemId = 23154,
		itemPos = { { x = 32446, y = 32390, z = 10 } },
	},
	-- glowing dirt
	[48063] = {
		itemId = 23154,
		itemPos = { { x = 32520, y = 32020, z = 8 } },
	},
	-- glowing dirt
	[48064] = {
		itemId = 23154,
		itemPos = { { x = 32131, y = 31361, z = 12 } },
	},
	-- glowing dirt
	[48065] = {
		itemId = 23154,
		itemPos = { { x = 33158, y = 32634, z = 8 } },
	},
	-- glowing dirt
	[48066] = {
		itemId = 23154,
		itemPos = { { x = 32112, y = 31388, z = 11 } },
	},
	-- glowing dirt
	[48067] = {
		itemId = 23154,
		itemPos = { { x = 32153, y = 31286, z = 7 } },
	},
	-- glowing dirt
	[48068] = {
		itemId = 23154,
		itemPos = { { x = 32115, y = 31356, z = 13 } },
	},
	-- glowing dirt
	[48069] = {
		itemId = 23154,
		itemPos = { { x = 33026, y = 31365, z = 8 } },
	},
	-- 2 itens diferentes com o mesmo action id
	[50022] = {
		{ itemId = 4634, itemPos = { { x = 32966, y = 32626, z = 5 } } }, -- shallow water
		{ itemId = 1720, itemPos = { { x = 32968, y = 32630, z = 7 } } }, -- waterfall
	},
	-- 4 itens diferentes com o mesmo action id
	[50080] = {
		{ -- grass
			itemId = 4515,
			itemPos = {
				{ x = 32067, y = 32260, z = 7 },
				{ x = 32067, y = 32261, z = 7 },
				{ x = 32067, y = 32263, z = 7 },
				{ x = 32067, y = 32266, z = 7 },
				{ x = 32067, y = 32268, z = 7 },
				{ x = 32067, y = 32269, z = 7 },
			},
		},
		{ itemId = 4521, itemPos = { { x = 32067, y = 32262, z = 7 } } }, -- grass
		{ -- grass
			itemId = 4522,
			itemPos = {
				{ x = 32067, y = 32264, z = 7 },
				{ x = 32067, y = 32267, z = 7 },
			},
		},
		{ itemId = 315, itemPos = { { x = 32067, y = 32265, z = 7 } } }, -- grass
	},
	-- 2 itens diferentes com o mesmo action id
	[50118] = {
		{ -- wood
			itemId = 7920,
			itemPos = {
				{ x = 32718, y = 31489, z = 11 },
				{ x = 32720, y = 31490, z = 11 },
				{ x = 32721, y = 31492, z = 11 },
				{ x = 32722, y = 31493, z = 11 },
			},
		},
		{ -- wood
			itemId = 7921,
			itemPos = {
				{ x = 32718, y = 31490, z = 11 },
				{ x = 32719, y = 31490, z = 11 },
				{ x = 32720, y = 31491, z = 11 },
				{ x = 32721, y = 31491, z = 11 },
				{ x = 32721, y = 31493, z = 11 },
				{ x = 32722, y = 31494, z = 11 },
				{ x = 32723, y = 31494, z = 11 },
			},
		},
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
