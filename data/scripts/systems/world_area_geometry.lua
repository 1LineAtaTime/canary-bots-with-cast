-- Fills the world area index (scripts/lib/world_areas.lua), which tells the area music, the city ambience and the bots
-- in which area or city a tile is. The surface areas come from the Cyclopedia catalogue of the client masks.
if not (WorldAreas and WorldAreas.register) then
	return
end

local CATALOGUE = CORE_DIRECTORY .. "/XML/cyclopedia-discovery-areas.json"

-- A mask is drawn on the ground floor and counts for the roofs and mountains above it, too.
local SURFACE = { 0, 1, 2, 3, 4, 5, 6, 7 }

-- Areas with other floors than the surface.
local FLOORS = {
	[33] = { 8, 9 }, -- Trolls' Cave
	[317] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 }, -- Rookgaard with its dungeons
}

-- Boxes on top of the mask.
local EXTRA = {
	[35] = { { x1 = 32130, y1 = 32360, x2 = 32230, y2 = 32450, floors = { 8 } } }, -- Fibula dungeon
}

-- Underground areas have no mask: a box around them, { x1, y1, x2, y2, first floor, last floor }.
local UNDERGROUND = {
	[31] = { 32124, 32260, 32259, 32357, 7, 12 }, -- Thais Underground
	[32] = { 32344, 32073, 32434, 32163, 7, 9 }, -- Thais Northern Dungeon
	[36] = { 32348, 32044, 32476, 32192, 12, 15 }, -- Mintwallin
	[37] = { 32269, 31757, 32365, 31851, 7, 9 }, -- Carlin Underground
	[44] = { 32596, 31898, 32745, 32032, 11, 15 }, -- Kazordoon Underground
	[48] = { 32362, 31861, 32612, 32067, 7, 13 }, -- Kazordoon Dwarf Mines
	[51] = { 32524, 31521, 32614, 31611, 7, 9 }, -- Ab'Dendriel Underground
	[52] = { 32708, 31527, 32848, 31735, 10, 15 }, -- Hellgate
	[67] = { 32911, 32264, 33085, 32529, 8, 12 }, -- Deeper Drefia
	[108] = { 32684, 32181, 32901, 32391, 9, 15 }, -- Pits of Inferno
	[115] = { 32212, 30975, 32350, 31146, 9, 14 }, -- Formorgar Mines
	[124] = { 32488, 31356, 32637, 31490, 7, 11 }, -- Beregar
	[126] = { 32541, 31313, 32805, 31560, 10, 15 }, -- Beregar Mines
	[140] = { 32946, 31419, 33049, 31544, 1, 4 }, -- Vengoth Mountain Caves
	[156] = { 32479, 31976, 32571, 32083, 12, 15 }, -- Underground Isle
	[158] = { 33212, 31891, 33302, 31981, 14, 15 }, -- Demonwar Dungeon
	[175] = { 32912, 31910, 33002, 32000, 8, 10 }, -- Gnomegate Golem Workshop
	[180] = { 32953, 31962, 33106, 32114, 11, 13 }, -- Venore Corym Dungeons
	[185] = { 32197, 32553, 32293, 32649, 7, 10 }, -- Upper Spike
	[186] = { 32198, 32553, 32288, 32643, 10, 12 }, -- Middle Spike
	[187] = { 32084, 32460, 32385, 32753, 12, 15 }, -- Lower Spike
	[191] = { 33245, 31746, 33335, 31836, 12, 14 }, -- Fury Hell
	[194] = { 32810, 32381, 32900, 32471, 9, 11 }, -- Drefia Spirit Grounds
	[205] = { 33525, 31863, 33617, 32028, 7, 10 }, -- Rathleton Ancient Sewers
	[216] = { 31945, 31838, 32035, 31928, 7, 9 }, -- Dawnport Underground Dungeons
	[218] = { 33502, 31587, 33592, 31677, 13, 15 }, -- Seacrest Grounds
	[219] = { 33491, 31894, 33611, 32011, 12, 15 }, -- Lower Glooth Factory East
	[223] = { 33543, 31852, 33747, 31987, 11, 13 }, -- Glooth Factory
	[230] = { 32223, 32766, 32341, 32882, 9, 12 }, -- Corym Black Market
	[246] = { 33691, 31687, 33781, 31777, 7, 9 }, -- Krailos Spider Lair
	[257] = { 33251, 31366, 33433, 31502, 11, 15 }, -- Halls of Ascension
	[258] = { 32843, 31489, 32933, 31579, 9, 11 }, -- The Dark Void
	[261] = { 33551, 30944, 33641, 31034, 13, 15 }, -- The First Dragon's Lair
	[262] = { 33238, 32228, 33328, 32318, 11, 13 }, -- Caverna Exanima
	[269] = { 33704, 32078, 33883, 32248, 13, 15 }, -- Gnome Deep Hub
	[300] = { 32949, 31449, 33081, 31598, 9, 15 }, -- Farmine City
	[318] = { 32919, 31823, 33053, 31984, 8, 13 }, -- Gnomegate
	[324] = { 32350, 32776, 32459, 32875, 1, 5 }, -- Liberty Bay Fortress
	[346] = { 32134, 31992, 32283, 32123, 12, 14 }, -- Dream Labyrinth
	[348] = { 32654, 32202, 32744, 32292, 7, 9 }, -- Haunted Nexus
	[353] = { 33731, 31030, 33821, 31120, 6, 8 }, -- Secluded Island
	[368] = { 33576, 31373, 33666, 31463, 9, 11 }, -- Zarganash
	[374] = { 33779, 32451, 33983, 32570, 13, 15 }, -- The Cube
	[392] = { 33119, 32447, 33216, 32581, 10, 13 }, -- Hyaena Lairs
	[393] = { 33090, 32281, 33180, 32371, 11, 13 }, -- Lion Sanctum
	[404] = { 33812, 31287, 33902, 31377, 8, 10 }, -- Trail to Rascacoon
	[412] = { 32632, 31672, 32742, 31814, 9, 12 }, -- Antrum of the Fallen
	[413] = { 32382, 31348, 32472, 31438, 14, 15 }, -- Grotto of the Lost
	[414] = { 32379, 31037, 32583, 31193, 14, 15 }, -- Dwelling of the Forgotten
	[415] = { 32616, 31780, 32706, 31870, 9, 11 }, -- Too Hot To Handle
	[426] = { 33283, 30941, 33373, 31031, 14, 15 }, -- Temporal Tides
	[431] = { 33625, 32877, 33715, 32967, 14, 15 }, -- Sparkling Pools
	[433] = { 33474, 32811, 33582, 32947, 13, 15 }, -- Primal Gnome Hub
	[446] = { 33707, 32498, 33870, 32636, 9, 13 }, -- Deeper Ingol
	[447] = { 33995, 31679, 34085, 31769, 9, 11 }, -- Iksupan
	[465] = { 31905, 31000, 31995, 31090, 5, 7 }, -- Secret Subarea
	[474] = { 34025, 31938, 34115, 32054, 13, 15 }, -- Blood Vestibule
	[477] = { 32985, 32866, 33075, 32956, 8, 10 }, -- Oskayaat Undercity
	[494] = { 33774, 31953, 33864, 32043, 8, 10 }, -- Podzilla Stalk
	[499] = { 33311, 32063, 33412, 32185, 7, 9 }, -- Chocolate Mines
	[500] = { 33370, 32142, 33460, 32232, 7, 9 }, -- Dessert Dungeons
	[502] = { 33988, 32291, 34139, 32542, 13, 15 }, -- azzilon - events
	[508] = { 32911, 31375, 33001, 31465, 5, 7 }, -- Bloody Tusks
	[510] = { 32494, 32474, 32691, 32667, 7, 12 }, -- Book World
	[512] = { 32834, 31377, 32993, 31548, 9, 15 }, -- Norcferatu Dungeons
	[513] = { 32804, 31487, 32894, 31577, 14, 15 }, -- RotG - Events
	[529] = { 32367, 32642, 32457, 32732, 11, 13 }, -- Crimson Court
	[533] = { 33844, 32608, 33943, 32699, 7, 9 }, -- Asura Citadel
	[545] = { 33911, 32595, 34054, 32687, 5, 7 }, -- Radiant Unbound
}

local function readCatalogue()
	local file = io.open(CATALOGUE, "r")
	if not file then
		return nil
	end
	local text = file:read("*a")
	file:close()

	local names, mainAreas, runs, order = {}, {}, {}, {}
	for id, name, kind, children, areaRuns in text:gmatch('"id":(%d+),"name":"(.-)","type":(%d+),"children":(%b[]),"runs":(%b[])') do
		id = tonumber(id)
		names[id] = name
		if kind == "1" then
			for child in children:gmatch("%d+") do
				mainAreas[tonumber(child)] = id
			end
		else
			order[#order + 1] = id
			runs[id] = areaRuns
		end
	end
	table.sort(order)
	return names, mainAreas, runs, order
end

-- Rows of the same width below each other become one rectangle: { x1, y1, x2, y2, x1, y1, ... }.
local function toRectangles(areaRuns)
	local rectangles, open = {}, {}
	for y, x1, x2 in areaRuns:gmatch("%[%d+,(%d+),(%d+),(%d+)%]") do
		y, x1, x2 = tonumber(y), tonumber(x1), tonumber(x2)
		local key = x1 .. "-" .. x2
		local bottom = open[key]
		if bottom and rectangles[bottom] == y - 1 then
			rectangles[bottom] = y
		else
			local size = #rectangles
			rectangles[size + 1], rectangles[size + 2], rectangles[size + 3], rectangles[size + 4] = x1, y, x2, y
			open[key] = size + 4
		end
	end
	return rectangles
end

local names, mainAreas, runs, order = readCatalogue()
if not names or #order == 0 then
	logger.warn("[WORLD_AREA] {} is missing or has no areas: no area music, no city ambience", CATALOGUE)
	return
end

local areas, underground = {}, {}
for _, id in ipairs(order) do
	local rectangles = toRectangles(runs[id])
	local box = UNDERGROUND[id]
	if #rectangles > 0 then
		areas[#areas + 1] = { id = id, mainArea = mainAreas[id], name = names[id], floors = FLOORS[id] or SURFACE, rects = rectangles, extra = EXTRA[id] }
	elseif box then
		local floors = {}
		for z = box[5], box[6] do
			floors[#floors + 1] = z
		end
		underground[#underground + 1] = { id = id, mainArea = mainAreas[id], name = names[id], floors = floors, rects = { box[1], box[2], box[3], box[4] }, approx = true }
	end
end

-- A mask wins over the box of an underground area.
for _, area in ipairs(underground) do
	areas[#areas + 1] = area
end
WorldAreas.register(areas)
