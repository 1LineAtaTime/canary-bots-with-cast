#include "pch.hpp"

#include "creatures/players/bot/bot_fishcore.hpp"

#include <gtest/gtest.h>

#include <random>

namespace {
	using namespace botfish;

	constexpr Range CAST { 7, 5 };
	constexpr int32_t RADIUS = 20;

	// A random piece of map: ponds, walls that block the sight, tiles nobody can stand on.
	struct World {
		static constexpr int32_t SIZE = 80;
		std::vector<char> water, walkable, walls;
		int64_t waterReads = 0;

		World(std::mt19937 &rng, int32_t ponds, int32_t openPct, int32_t wallPct) :
			water(SIZE * SIZE), walkable(SIZE * SIZE), walls(SIZE * SIZE) {
			const auto pick = [&rng](int32_t from, int32_t to) { return std::uniform_int_distribution<int32_t>(from, to)(rng); };
			for (size_t i = 0; i < walkable.size(); ++i) {
				walkable[i] = pick(1, 100) <= openPct;
				walls[i] = pick(1, 100) <= wallPct;
			}
			for (int32_t n = 0; n < ponds; ++n) {
				const int32_t left = pick(0, SIZE - 1), top = pick(0, SIZE - 1), width = pick(1, 6), height = pick(1, 6);
				for (int32_t y = top; y < std::min(SIZE, top + height); ++y) {
					for (int32_t x = left; x < std::min(SIZE, left + width); ++x) {
						water[y * SIZE + x] = 1;
						walkable[y * SIZE + x] = 0;
					}
				}
			}
		}

		static bool inside(int32_t x, int32_t y) {
			return x >= 0 && y >= 0 && x < SIZE && y < SIZE;
		}
		bool isWater(int32_t x, int32_t y) {
			++waterReads;
			return inside(x, y) && water[y * SIZE + x];
		}
		bool isWalkable(int32_t x, int32_t y) const {
			return inside(x, y) && walkable[y * SIZE + x];
		}
		bool sees(Cell from, Cell to) const {
			return !walls[((from.y + to.y) / 2) * SIZE + (from.x + to.x) / 2];
		}
	};

	struct Found {
		bool ok = false;
		Cell stand;
		std::vector<Cell> castable;
		int32_t budget = 0;

		bool operator==(const Found &) const = default;
	};

	// The search as it was before ClearWaterMap: every tile of every casting box is read from the map.
	Found reference(World &world, Cell from, int32_t budget) {
		for (int32_t r = 0; r <= RADIUS; ++r) {
			std::vector<Cell> ring;
			for (int32_t dx = -r; dx <= r; ++dx) {
				for (int32_t dy = -r; dy <= r; ++dy) {
					if (std::max(std::abs(dx), std::abs(dy)) == r && world.isWalkable(from.x + dx, from.y + dy)) {
						ring.push_back({ from.x + dx, from.y + dy });
					}
				}
			}
			std::sort(ring.begin(), ring.end(), [&](const Cell &a, const Cell &b) {
				return std::abs(a.x - from.x) + std::abs(a.y - from.y) < std::abs(b.x - from.x) + std::abs(b.y - from.y);
			});
			for (const Cell &stand : ring) {
				std::vector<Cell> castable;
				[&] {
					for (int32_t dy = -CAST.y; dy <= CAST.y; ++dy) {
						for (int32_t dx = -CAST.x; dx <= CAST.x; ++dx) {
							const Cell target { stand.x + dx, stand.y + dy };
							if (!world.isWater(target.x, target.y)) {
								continue;
							}
							if (budget <= 0) {
								return;
							}
							--budget;
							if (world.sees(stand, target)) {
								castable.push_back(target);
							}
						}
					}
				}();
				if (!castable.empty()) {
					return { true, stand, castable, budget };
				}
				if (budget <= 0) {
					return { false, {}, {}, budget };
				}
			}
		}
		return { false, {}, {}, budget };
	}

	Found search(World &world, Cell from, int32_t budget) {
		const ClearWaterMap water(from, RADIUS + CAST.x, RADIUS + CAST.y, [&](int32_t x, int32_t y) { return world.isWater(x, y); });
		Found found;
		found.ok = findNearestStand(
			from, RADIUS, CAST, water, [&](int32_t x, int32_t y) { return world.isWalkable(x, y); },
			[&](const Cell &stand, const Cell &target) { return world.sees(stand, target); }, budget, found.stand, found.castable
		);
		if (!found.ok) {
			found.stand = {};
			found.castable.clear();
		}
		found.budget = budget;
		return found;
	}
}

TEST(BotFishingSpotTest, FindsExactlyWhatTheOldSearchFound) {
	std::mt19937 rng(189);
	int hits = 0, misses = 0, spent = 0;
	for (int i = 0; i < 1500; ++i) {
		World world(rng, i % 7, 20 + (i * 13) % 80, i % 4 == 0 ? 95 : (i * 7) % 60);
		const Cell from { 25 + i % 30, 25 + (i / 30) % 30 };
		const int32_t budget = i % 5 == 0 ? i % 40 : 500;
		const auto expected = reference(world, from, budget);
		const auto actual = search(world, from, budget);
		EXPECT_EQ(actual, expected) << "world" << i;
		hits += expected.ok;
		misses += !expected.ok;
		spent += expected.budget == 0;
	}
	// The worlds really cover all three endings.
	EXPECT_TRUE(hits > 300);
	EXPECT_TRUE(misses > 200);
	EXPECT_TRUE(spent > 20);
}

TEST(BotFishingSpotTest, ReadsEachTileOnce) {
	std::mt19937 rng(7);
	World dry(rng, 0, 100, 0);
	EXPECT_FALSE(reference(dry, { 40, 40 }, 500).ok);
	const auto before = dry.waterReads;
	dry.waterReads = 0;
	EXPECT_FALSE(search(dry, { 40, 40 }, 500).ok);
	EXPECT_EQ(before, 277365);
	EXPECT_EQ(dry.waterReads, 2805);
}
