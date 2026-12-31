#include "pch.hpp"

#include "creatures/players/bot/bot_residentcore.hpp"

#include <gtest/gtest.h>

#include <set>

namespace {
	using namespace botresident;

	// A small floor drawn as text: '.' free, '#' wall, 'D' door, 'S' stairs, 'x' scripted, 'h' house, 'p' protection zone.
	struct Floor {
		std::vector<std::string> rows;

		TileFacts operator()(const Cell &c) const {
			if (c.z != 7 || c.y < 0 || c.y >= static_cast<int32_t>(rows.size()) || c.x < 0 || c.x >= static_cast<int32_t>(rows[static_cast<size_t>(c.y)].size())) {
				return {};
			}
			const char t = rows[static_cast<size_t>(c.y)][static_cast<size_t>(c.x)];
			return { .walkable = t != '#', .scripted = t == 'x', .door = t == 'D', .portal = t == 'S', .house = t == 'h', .protectionZone = t == 'p' };
		}
	};

	Spot street(int32_t x, int32_t y, int32_t radius = 0) {
		return { .area = "test", .pos = { x, y, 7 }, .radius = radius };
	}

	const auto nobodyThere = [](const Cell &) { return false; };
}

TEST(BotResidentTest, CountPerIslandFollowsTheLoadedBots) {
	EXPECT_EQ(countPerIsland(500, 2), 10);
	EXPECT_EQ(countPerIsland(200, 2), 4);
	EXPECT_EQ(countPerIsland(100, 2), 2);
	EXPECT_EQ(countPerIsland(50, 2), 1);
	EXPECT_EQ(countPerIsland(5, 2), 1);
	EXPECT_EQ(countPerIsland(997, 2), 20);
	EXPECT_EQ(countPerIsland(20000, 100), 20);
	EXPECT_EQ(countPerIsland(0, 2), 0);
	EXPECT_EQ(countPerIsland(500, 0), 0);
	EXPECT_EQ(countPerIsland(500, -3), 0);
}

TEST(BotResidentTest, TimeOfDayKeepsOneAndNeverAddsAny) {
	EXPECT_EQ(activeTarget(10, false, 20), 10);
	EXPECT_EQ(activeTarget(10, true, 100), 10);
	EXPECT_EQ(activeTarget(10, true, 45), 5);
	EXPECT_EQ(activeTarget(10, true, 1), 1);
	EXPECT_EQ(activeTarget(10, true, 0), 1);
	EXPECT_EQ(activeTarget(10, true, 250), 10);
	EXPECT_EQ(activeTarget(0, true, 100), 0);
	EXPECT_EQ(activeTarget(0, false, 100), 0);
}

TEST(BotResidentTest, EveryRankHasALevelUpTo8OneOfThemIsTheRareOne) {
	int32_t rare = 0;
	std::set<int32_t> levels;
	for (int32_t rank = 1; rank <= RANKS; ++rank) {
		const int32_t level = levelOfRank(rank);
		rare += level == 0;
		EXPECT_TRUE(level >= 0 && level <= 8);
		levels.insert(level);
	}
	EXPECT_EQ(rare, 1);
	EXPECT_EQ(levelOfRank(RARE_RANK), 0);
	EXPECT_EQ(levels.size(), size_t { 9 }) << "all of 1-8 appear";
	EXPECT_EQ(levelOfRank(0), 0);
	EXPECT_EQ(levelOfRank(RANKS + 1), 0);
	for (const Island island : ALL_ISLANDS) {
		EXPECT_TRUE(rareLevelMax(island) >= RARE_LEVEL_MIN);
		Island back {};
		EXPECT_TRUE(islandOfTown(islandTown(island), back) && back == island);
		EXPECT_TRUE(parseIsland(islandName(island), back) && back == island);
	}
	EXPECT_EQ(rareLevelMax(Island::Dawnport), 19) << "20 leaves Dawnport";
	Island none {};
	EXPECT_FALSE(islandOfTown(8, none));
}

TEST(BotResidentTest, WalkRuleRefusesEverythingAStepCouldTrigger) {
	const Floor floor { { "........", ".xDSh...", "........" } };
	const Surroundings around { .hostile = { { 7, 1, 7 } } };
	const Surroundings calm;
	EXPECT_EQ(walkRule({ 0, 0, 7 }, calm, floor), Refusal::None);
	EXPECT_EQ(walkRule({ 1, 1, 7 }, calm, floor), Refusal::Scripted);
	EXPECT_EQ(walkRule({ 2, 1, 7 }, calm, floor), Refusal::Door);
	EXPECT_EQ(walkRule({ 3, 1, 7 }, calm, floor), Refusal::Portal);
	EXPECT_EQ(walkRule({ 4, 1, 7 }, calm, floor), Refusal::House);
	EXPECT_EQ(walkRule({ 9, 9, 7 }, calm, floor), Refusal::NotWalkable);
	EXPECT_EQ(walkRule({ 1, 0, 7 }, around, floor), Refusal::NearHostile) << "six tiles";
	EXPECT_EQ(walkRule({ 0, 0, 7 }, around, floor), Refusal::None) << "seven tiles";
}

TEST(BotResidentTest, StandRuleKeepsDoorsStairsTemplesCountersAndPassagesFree) {
	const Floor floor { {
		"###########",
		"#....#....#",
		"#....D....#",
		"#....#....#",
		"#.........#",
		"#....#....#",
		"#....#...S#",
		"###########",
	} };
	const Surroundings calm;
	EXPECT_EQ(standRule({ 2, 2, 7 }, calm, floor), Refusal::None);
	EXPECT_EQ(standRule({ 4, 2, 7 }, calm, floor), Refusal::NearDoor);
	EXPECT_EQ(standRule({ 8, 5, 7 }, calm, floor), Refusal::NearDoor) << "next to the stairs";
	EXPECT_EQ(standRule({ 5, 4, 7 }, calm, floor), Refusal::Passage) << "the gap in the wall";
	const Surroundings temple { .temples = { { 2, 2, 7 } } };
	EXPECT_EQ(standRule({ 3, 3, 7 }, temple, floor), Refusal::TempleTile);
	EXPECT_EQ(walkRule({ 3, 3, 7 }, temple, floor), Refusal::None) << "walking over it is fine";
	const Surroundings npc { .npcs = { { "seller", { 2, 2, 7 } } } };
	EXPECT_EQ(standRule({ 2, 3, 7 }, npc, floor), Refusal::CustomerTile);
	EXPECT_EQ(standRule({ 2, 4, 7 }, npc, floor), Refusal::None) << "two tiles away with nothing between";
}

TEST(BotResidentTest, TheTileBeforeACounterBelongsToTheCustomer) {
	const Floor floor { { ".......", ".......", "..###..", ".......", "......." } };
	const std::vector<Npc> npcs { { "seller", { 3, 1, 7 } } };
	EXPECT_TRUE(isCustomerTile({ 3, 3, 7 }, npcs, floor));
	EXPECT_FALSE(isCustomerTile({ 2, 3, 7 }, npcs, floor));
	EXPECT_FALSE(isCustomerTile({ 3, 4, 7 }, npcs, floor));
}

TEST(BotResidentTest, ASpotNeedsItsNPCWithinTalkRange) {
	const Floor floor { std::vector<std::string>(20, std::string(20, '.')) };
	Spot good { .area = "shop", .pos = { 5, 5, 7 }, .kind = SpotKind::Npc, .radius = 2, .npc = "norma" };
	Spot tooFar = good, missing = good;
	tooFar.pos = { 12, 5, 7 };
	missing.npc = "willie";
	CheckedSet set;
	set.build({ good, tooFar, missing }, { .npcs = { { "norma", { 5, 8, 7 } } } }, floor);
	EXPECT_EQ(set.spots()[0].refusal, Refusal::None);
	EXPECT_EQ(set.spots()[1].refusal, Refusal::NpcTooFar);
	EXPECT_EQ(set.spots()[2].refusal, Refusal::NpcMissing);
	EXPECT_EQ(set.spots()[2].area, -1);
	for (const Cell &place : set.spots()[0].places) {
		EXPECT_TRUE(distance(place, { 5, 8, 7 }) <= TALK_DISTANCE) << "every place beside the spot is in talk range too";
		EXPECT_TRUE(distance(place, { 5, 8, 7 }) >= 2);
	}
}

TEST(BotResidentTest, AreasEndAtDoorsAndAWayNeverLeavesItsArea) {
	const Floor floor { {
		"#############",
		"#.....#.....#",
		"#.....#.....#",
		"#.....D.....#",
		"#.....#.....#",
		"#.....#.....#",
		"#############",
	} };
	CheckedSet set;
	set.build({ street(2, 2), street(3, 4), street(10, 2) }, {}, floor);
	EXPECT_EQ(set.areas(), 2);
	EXPECT_EQ(set.spots()[0].area, set.spots()[1].area);
	EXPECT_NE(set.spots()[0].area, set.spots()[2].area);
	EXPECT_EQ(set.splits().size(), size_t { 1 }) << "one label in two parts is reported";
	EXPECT_FALSE(set.contains({ 6, 3, 7 })) << "the door";
	EXPECT_TRUE(set.findPath({ 2, 2, 7 }, { 10, 2, 7 }, nobodyThere).empty());
	const auto way = set.findPath({ 2, 2, 7 }, { 3, 4, 7 }, nobodyThere);
	ASSERT_FALSE(way.empty());
	EXPECT_TRUE((way.back() == Cell { 3, 4, 7 }));
}

TEST(BotResidentTest, AWayIsMadeOfSingleStepsGoesAroundPeopleAndPrefersStraightSteps) {
	const Floor floor { std::vector<std::string>(9, std::string(9, '.')) };
	CheckedSet set;
	set.build({ street(4, 4) }, {}, floor);
	const auto check = [&](const std::vector<Cell> &way, Cell at, const Cell &goal) {
		for (const Cell &step : way) {
			EXPECT_EQ(distance(at, step), 1);
			EXPECT_TRUE(set.contains(step));
			at = step;
		}
		EXPECT_EQ(at, goal);
	};
	const auto straight = set.findPath({ 1, 4, 7 }, { 7, 4, 7 }, nobodyThere);
	EXPECT_EQ(straight.size(), size_t { 6 });
	check(straight, { 1, 4, 7 }, { 7, 4, 7 });
	const Cell person { 4, 4, 7 };
	const auto around = set.findPath({ 1, 4, 7 }, { 7, 4, 7 }, [&](const Cell &c) { return c == person; });
	check(around, { 1, 4, 7 }, { 7, 4, 7 });
	EXPECT_EQ(std::ranges::find(around, person), around.end());
	const auto corner = set.findPath({ 1, 1, 7 }, { 3, 3, 7 }, nobodyThere);
	EXPECT_EQ(corner.size(), size_t { 4 }) << "two diagonal steps would take longer";
	const auto nearest = set.findNearest({ 1, 1, 7 }, nobodyThere, [](const Cell &c) { return c.x >= 3; });
	EXPECT_EQ(nearest.size(), size_t { 2 });
}

TEST(BotResidentTest, APlayerCloseToASpotIsOnThatIsland) {
	const Floor floor { std::vector<std::string>(5, std::string(60, '.')) };
	Spot second = street(50, 2);
	second.island = Island::Newhaven;
	CheckedSet set;
	set.build({ street(2, 2), second }, {}, floor);
	Island island {};
	EXPECT_TRUE(set.nearIsland({ 10, 2, 7 }, ROAM_RADIUS, island) && island == Island::Rookgaard);
	EXPECT_TRUE(set.nearIsland({ 40, 2, 7 }, ROAM_RADIUS, island) && island == Island::Newhaven);
	EXPECT_FALSE(set.nearIsland({ 2, 90, 7 }, ROAM_RADIUS, island));
}

TEST(BotResidentTest, TheIslandsWithoutFightsEndBeforeTheMainland) {
	for (const Cell &c : { Cell { 32097, 32219, 7 }, Cell { 32083, 32190, 10 }, Cell { 32063, 31894, 6 }, Cell { 32063, 31940, 7 }, Cell { 32555, 32499, 7 }, Cell { 32536, 32516, 8 } }) {
		EXPECT_TRUE(onStarterIsland(c)) << c.x << c.y;
	}
	// Thais, Carlin, Kazordoon, Ab'Dendriel, Vega, Senja, Isle of the Kings, Liberty Bay, Meriana
	for (const Cell &c : { Cell { 32369, 32241, 7 }, Cell { 32360, 31782, 7 }, Cell { 32649, 31925, 11 }, Cell { 32732, 31634, 7 }, Cell { 32027, 31692, 7 }, Cell { 32125, 31667, 7 }, Cell { 32190, 31957, 7 }, Cell { 32317, 32826, 7 }, Cell { 32346, 32625, 7 } }) {
		EXPECT_FALSE(onStarterIsland(c)) << c.x << c.y;
	}
}

TEST(BotResidentTest, OneResidentPerSpotAndPerTile) {
	SpotBook book;
	EXPECT_TRUE(book.take(1, 0, { 5, 5, 7 }));
	EXPECT_FALSE(book.take(2, 0, { 6, 5, 7 })) << "the spot is taken";
	EXPECT_FALSE(book.take(2, 1, { 5, 5, 7 })) << "the tile is taken";
	EXPECT_TRUE(book.take(2, 1, { 6, 5, 7 }));
	EXPECT_TRUE(book.take(1, 2, { 7, 5, 7 })) << "moving on frees the old one";
	EXPECT_TRUE(book.take(3, 0, { 5, 5, 7 }));
	EXPECT_EQ(book.spotOf(1), 2);
	book.release(1);
	EXPECT_EQ(book.spotOf(1), -1);
	EXPECT_EQ(book.size(), size_t { 2 });
}
