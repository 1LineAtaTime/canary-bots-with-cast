/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (c) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "creatures/players/player.hpp"
#include "items/tile.hpp"
#include "map/map.hpp"
#include "map/navigation_snapshot.hpp"
#include "map/utils/mapsector.hpp"

#ifndef USE_PRECOMPILED_HEADERS
	#include <algorithm>
	#include <cstddef>
	#include <memory>
	#include <random>
	#include <string>
	#include <utility>
	#include <vector>
#endif

TEST(NavigationSnapshotTest, ResolvesCellsOnlyInsideTheCapturedRegion) {
	constexpr uint16_t centerX = 100;
	constexpr uint16_t centerY = 100;
	constexpr uint8_t z = 7;
	constexpr uint32_t sectorIndex = (centerX / SECTOR_SIZE) | ((centerY / SECTOR_SIZE) << 16);

	NavSectorSnapshot::Cells cells;
	auto &expectedCell = cells[(centerX & SECTOR_MASK) * SECTOR_SIZE + ((centerY + 1) & SECTOR_MASK)];
	expectedCell.flags = NavCellFlag::HasGround | NavCellFlag::BlockSolid;
	expectedCell.groundId = 4526;

	auto sector = std::make_shared<const NavSectorSnapshot>(sectorIndex, z, 11, 19, std::move(cells));
	NavRegionSnapshot region(3, Position(centerX, centerY, z), 4, { sector });

	const auto* cell = region.getCell(Position(centerX, static_cast<uint16_t>(centerY + 1), z));
	ASSERT_NE(cell, nullptr);
	EXPECT_EQ(cell->groundId, 4526);
	EXPECT_TRUE(cell->hasFlag(NavCellFlag::HasGround));
	EXPECT_TRUE(cell->hasFlag(NavCellFlag::BlockSolid));
	EXPECT_EQ(region.getCell(Position(centerX + 5, centerY, z)), nullptr);
	EXPECT_EQ(region.getCell(Position(centerX, centerY, z + 1)), nullptr);
}

TEST(NavigationSnapshotTest, TracksTopologyAndOccupancyIndependently) {
	MapSector sector;
	EXPECT_EQ(sector.getTopologyRevision(7), 1);
	EXPECT_EQ(sector.getOccupancyRevision(7), 1);

	EXPECT_EQ(sector.markTopologyChanged(7), 2);
	EXPECT_EQ(sector.getTopologyRevision(7), 2);
	EXPECT_EQ(sector.getOccupancyRevision(7), 1);

	EXPECT_EQ(sector.markOccupancyChanged(7, 3, 5), 2);
	EXPECT_EQ(sector.getTopologyRevision(7), 2);
	EXPECT_EQ(sector.getOccupancyRevision(7), 2);

	// The revision and the changed cell leave the sector together, once.
	NavigationDirtyCells dirtyCells {};
	EXPECT_EQ(sector.takeOccupancyDirtyCells(7, dirtyCells), 2);
	constexpr size_t changedCell = 3 * SECTOR_SIZE + 5;
	NavigationDirtyCells expectedCells {};
	expectedCells[changedCell / 64] = uint64_t { 1 } << (changedCell % 64);
	EXPECT_EQ(dirtyCells, expectedCells);

	EXPECT_EQ(sector.takeOccupancyDirtyCells(7, dirtyCells), 2);
	EXPECT_EQ(dirtyCells, NavigationDirtyCells {});
}

TEST(NavigationSnapshotTest, ReadsCachedTopologyWithoutMaterializingTiles) {
	constexpr Position position(100, 100, 7);
	Map map;
	BasicTile cachedTile;
	cachedTile.flags = TILESTATE_PROTECTIONZONE;
	cachedTile.ground = map.getBasicItemFromCache(4526);
	map.setBasicTile(position.x, position.y, position.z, cachedTile);

	auto* sector = map.getMapSector(position.x, position.y);
	ASSERT_NE(sector, nullptr);
	const auto floor = sector->getFloor(position.z);
	ASSERT_NE(floor, nullptr);
	ASSERT_EQ(floor->getTile(position.x, position.y), nullptr);
	ASSERT_NE(floor->getTileCache(position.x, position.y), nullptr);
	const auto topologyRevision = sector->getTopologyRevision(position.z);

	const auto snapshot = map.getNavigationSnapshot(position, 0);
	const auto* cell = snapshot->getCell(position);
	ASSERT_NE(cell, nullptr);
	EXPECT_EQ(cell->groundId, 4526);
	EXPECT_TRUE(cell->hasFlag(NavCellFlag::HasGround));
	EXPECT_TRUE(cell->hasFlag(NavCellFlag::ProtectionZone));
	EXPECT_EQ(floor->getTile(position.x, position.y), nullptr);
	EXPECT_EQ(sector->getTopologyRevision(position.z), topologyRevision);
}

// Occupancy refresh after a creature moves. The sector records which cells
// changed so that a refresh reads back only those; these tests hold it to the
// contract that matters: the result is the one a full rescan produces.
namespace {
	constexpr uint8_t OCCUPIED_Z = 7;
	// Spans sectors 1..3 on both axes, so moves cross sector boundaries.
	constexpr uint16_t OCCUPIED_MIN = 28;
	constexpr uint16_t OCCUPIED_MAX = 52;
	constexpr uint16_t OCCUPIED_SIDE = OCCUPIED_MAX - OCCUPIED_MIN + 1;
	constexpr size_t OCCUPIED_SLOTS = static_cast<size_t>(OCCUPIED_SIDE) * OCCUPIED_SIDE;
	constexpr Position OCCUPIED_CENTER(40, 40, OCCUPIED_Z);
	constexpr uint8_t OCCUPIED_RADIUS = 8;

	size_t occupiedSlot(uint16_t x, uint16_t y) {
		return static_cast<size_t>(x - OCCUPIED_MIN) * OCCUPIED_SIDE + static_cast<size_t>(y - OCCUPIED_MIN);
	}

	bool sameCell(const NavRegionSnapshot &left, const NavRegionSnapshot &right, const Position &position) {
		const auto* a = left.getCell(position);
		const auto* b = right.getCell(position);
		return a && b && *a == *b;
	}

	class OccupiedArea {
	public:
		explicit OccupiedArea(unsigned seed) :
			rng(seed) {
			tiles.resize(OCCUPIED_SLOTS);
			for (uint16_t x = OCCUPIED_MIN; x <= OCCUPIED_MAX; ++x) {
				for (uint16_t y = OCCUPIED_MIN; y <= OCCUPIED_MAX; ++y) {
					// A fifth of the area has no tile at all.
					if (randomBelow(5) == 0) {
						continue;
					}
					MapSector* sector = map.getBestMapSector(x, y);
					const auto floor = sector->createFloor(OCCUPIED_Z);
					const auto tile = std::make_shared<DynamicTile>(Position(x, y, OCCUPIED_Z));
					floor->setTile(x, y, tile);
					tiles[occupiedSlot(x, y)] = tile;
				}
			}
		}

		Map &getMap() {
			return map;
		}

		const std::shared_ptr<const NavRegionSnapshot> &snapshot() const {
			return last;
		}

		void request() {
			last = map.getNavigationSnapshot(OCCUPIED_CENTER, OCCUPIED_RADIUS);
		}

		void addCreature() {
			auto creature = std::make_shared<Player>();
			const size_t at = randomOccupiableSlot();
			tiles[at]->makeCreatures()->push_back(creature);
			map.markNavigationOccupancyChanged(tiles[at]->getPosition());
			creatures.emplace_back(std::move(creature), at);
		}

		void removeCreature(size_t which) {
			const size_t at = creatures[which].second;
			leave(creatures[which].first, *tiles[at]);
			map.markNavigationOccupancyChanged(tiles[at]->getPosition());
			creatures.erase(creatures.begin() + static_cast<std::ptrdiff_t>(which));
		}

		void relocateCreature(size_t which) {
			const size_t from = creatures[which].second;
			const size_t to = randomOccupiableSlot();
			leave(creatures[which].first, *tiles[from]);
			tiles[to]->makeCreatures()->push_back(creatures[which].first);
			map.markNavigationOccupancyChanged(tiles[from]->getPosition());
			map.markNavigationOccupancyChanged(tiles[to]->getPosition());
			creatures[which].second = to;
		}

		size_t creatureCount() const {
			return creatures.size();
		}

		size_t randomBelow(size_t bound) {
			return static_cast<size_t>(std::uniform_int_distribution<size_t>(0, bound - 1)(rng));
		}

		size_t creatureCountAt(const Position &position) const {
			const auto &tile = tiles[occupiedSlot(position.x, position.y)];
			if (!tile) {
				return 0;
			}
			const auto* creaturesOnTile = tile->getCreatures();
			return creaturesOnTile ? creaturesOnTile->size() : 0;
		}

	private:
		static void leave(const std::shared_ptr<Player> &creature, Tile &tile) {
			auto* creaturesOnTile = tile.getCreatures();
			creaturesOnTile->erase(std::ranges::find(*creaturesOnTile, creature));
		}

		size_t randomOccupiableSlot() {
			size_t slot = randomBelow(OCCUPIED_SLOTS);
			while (!tiles[slot]) {
				slot = (slot + 1) % OCCUPIED_SLOTS;
			}
			return slot;
		}

		Map map;
		std::mt19937 rng;
		std::vector<std::shared_ptr<Tile>> tiles {};
		std::vector<std::pair<std::shared_ptr<Player>, size_t>> creatures {};
		std::shared_ptr<const NavRegionSnapshot> last;
	};

	// A player is visible and cannot be pushed, so a cell's occupancy is a
	// function of how many of them stand on its tile.
	void expectSnapshotMatchesTiles(const NavRegionSnapshot &snapshot, const OccupiedArea &area) {
		for (int32_t x = OCCUPIED_CENTER.x - OCCUPIED_RADIUS; x <= OCCUPIED_CENTER.x + OCCUPIED_RADIUS; ++x) {
			for (int32_t y = OCCUPIED_CENTER.y - OCCUPIED_RADIUS; y <= OCCUPIED_CENTER.y + OCCUPIED_RADIUS; ++y) {
				const auto position = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), OCCUPIED_Z);
				const auto* cell = snapshot.getCell(position);
				ASSERT_NE(cell, nullptr) << position.toString();
				const size_t expected = area.creatureCountAt(position);
				EXPECT_EQ(cell->blockingCreatures, expected) << position.toString();
				EXPECT_EQ(cell->hasNonInvisibleCreature, expected > 0) << position.toString();
				EXPECT_EQ(cell->pushableMonsters, 0) << position.toString();
				EXPECT_EQ(cell->hasUnpushableCreature, expected > 0) << position.toString();
			}
		}
	}

	// Makes the next capture read every tile again instead of trusting the
	// cached cells.
	void forceFullRescan(OccupiedArea &area) {
		constexpr auto firstSector = static_cast<uint32_t>(OCCUPIED_CENTER.x - OCCUPIED_RADIUS) / SECTOR_SIZE;
		constexpr auto lastSector = static_cast<uint32_t>(OCCUPIED_CENTER.x + OCCUPIED_RADIUS) / SECTOR_SIZE;
		for (uint32_t sectorX = firstSector; sectorX <= lastSector; ++sectorX) {
			for (uint32_t sectorY = firstSector; sectorY <= lastSector; ++sectorY) {
				area.getMap().getBestMapSector(sectorX * SECTOR_SIZE, sectorY * SECTOR_SIZE)->markTopologyChanged(OCCUPIED_Z);
			}
		}
	}

	// Creature counts of the captured region, row by row.
	std::vector<size_t> creatureCountsAround(const OccupiedArea &area) {
		std::vector<size_t> counts;
		for (int32_t x = OCCUPIED_CENTER.x - OCCUPIED_RADIUS; x <= OCCUPIED_CENTER.x + OCCUPIED_RADIUS; ++x) {
			for (int32_t y = OCCUPIED_CENTER.y - OCCUPIED_RADIUS; y <= OCCUPIED_CENTER.y + OCCUPIED_RADIUS; ++y) {
				counts.push_back(area.creatureCountAt(Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), OCCUPIED_Z)));
			}
		}
		return counts;
	}
} // namespace

TEST(NavigationSnapshotTest, RefreshRechecksStationaryPlayersIncludingGhosts) {
	Map map;
	const Position here(101, 102, 7);
	const Position nearby(102, 102, 7);
	auto* sector = map.getBestMapSector(here.x, here.y);
	auto floor = sector->createFloor(here.z);
	auto tile = std::make_shared<DynamicTile>(here);
	floor->setTile(here.x, here.y, tile);
	auto player = std::make_shared<Player>();
	tile->makeCreatures()->push_back(player);
	map.markNavigationOccupancyChanged(here);
	const auto original = map.getNavigationSnapshot(here, 2);
	ASSERT_NE(original->getCell(here), nullptr);
	ASSERT_EQ(original->getCell(here)->blockingCreatures, 1);

	for (const auto expected : { 0, 1 }) {
		player->switchGhostMode();
		map.markNavigationOccupancyChanged(nearby);
		const auto refreshed = map.getNavigationSnapshot(here, 2);
		ASSERT_NE(refreshed->getCell(here), nullptr);
		EXPECT_EQ(refreshed->getCell(here)->blockingCreatures, expected);
		EXPECT_EQ(refreshed->getCell(here)->hasNonInvisibleCreature, expected != 0);
		EXPECT_EQ(original->getCell(here)->blockingCreatures, 1);
	}
}

TEST(NavigationSnapshotTest, IncrementalRefreshMatchesAFullRescan) {
	OccupiedArea area(1);
	for (size_t index = 0; index < 4; ++index) {
		area.addCreature();
	}
	area.request();
	const auto before = area.snapshot();
	expectSnapshotMatchesTiles(*before, area);

	// A cell holds counts, not identities, so a refresh changes exactly the
	// cells whose creature count moved.
	const auto countsBefore = creatureCountsAround(area);
	area.relocateCreature(0);
	area.relocateCreature(1);
	const auto countsAfter = creatureCountsAround(area);
	size_t expectedChangedCells = 0;
	for (size_t index = 0; index < countsBefore.size(); ++index) {
		expectedChangedCells += countsBefore[index] != countsAfter[index];
	}
	area.request();
	const auto incremental = area.snapshot();
	expectSnapshotMatchesTiles(*incremental, area);

	// A full rescan must agree with the incremental refresh cell for cell.
	forceFullRescan(area);
	area.request();
	const auto fullRescan = area.snapshot();
	expectSnapshotMatchesTiles(*fullRescan, area);
	size_t changedCells = 0;
	size_t comparedCells = 0;
	for (int32_t x = OCCUPIED_CENTER.x - OCCUPIED_RADIUS; x <= OCCUPIED_CENTER.x + OCCUPIED_RADIUS; ++x) {
		for (int32_t y = OCCUPIED_CENTER.y - OCCUPIED_RADIUS; y <= OCCUPIED_CENTER.y + OCCUPIED_RADIUS; ++y) {
			const auto position = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), OCCUPIED_Z);
			EXPECT_TRUE(sameCell(*incremental, *fullRescan, position)) << position.toString();
			const bool changed = !sameCell(*before, *incremental, position);
			EXPECT_EQ(changed, countsBefore[comparedCells] != countsAfter[comparedCells]) << position.toString();
			changedCells += changed;
			++comparedCells;
		}
	}
	EXPECT_EQ(changedCells, expectedChangedCells);
	EXPECT_GT(changedCells, 0);
	EXPECT_EQ(comparedCells, 17 * 17);
}

TEST(NavigationSnapshotTest, PropertyAnySequenceOfMovesMatchesTheTiles) {
	// For every sequence of adds, removals, relocations and captures, a capture
	// equals what stands on the tiles, and is cell for cell the capture a full
	// rescan would have produced.
	for (unsigned seed = 1; seed <= 12; ++seed) {
		OccupiedArea area(seed * 7919);
		area.addCreature();
		area.request();
		SCOPED_TRACE("seed = " + std::to_string(seed));
		for (size_t step = 0; step < 400; ++step) {
			const size_t roll = area.randomBelow(100);
			if (roll < 15 && area.creatureCount() < 24) {
				area.addCreature();
			} else if (roll < 25 && area.creatureCount() > 1) {
				area.removeCreature(area.randomBelow(area.creatureCount()));
			} else {
				area.relocateCreature(area.randomBelow(area.creatureCount()));
			}
			if (step % 8 != 0) {
				continue;
			}

			area.request();
			const auto incremental = area.snapshot();
			expectSnapshotMatchesTiles(*incremental, area);
			forceFullRescan(area);
			area.request();
			const auto fullRescan = area.snapshot();
			for (int32_t x = OCCUPIED_CENTER.x - OCCUPIED_RADIUS; x <= OCCUPIED_CENTER.x + OCCUPIED_RADIUS; ++x) {
				for (int32_t y = OCCUPIED_CENTER.y - OCCUPIED_RADIUS; y <= OCCUPIED_CENTER.y + OCCUPIED_RADIUS; ++y) {
					const auto position = Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), OCCUPIED_Z);
					EXPECT_TRUE(sameCell(*incremental, *fullRescan, position)) << position.toString();
				}
			}
		}
	}
}
