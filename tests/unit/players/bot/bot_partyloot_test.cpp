#include "pch.hpp"

#include "creatures/players/bot/bot_partylootcore.hpp"

#include <gtest/gtest.h>

namespace {
	using namespace botpartyloot;

	constexpr uint32_t EK = 1, ED = 2, MS = 3, RP = 4;

	Member leader(int32_t x, int32_t y, int32_t goal = -1) {
		return { EK, x, y, true, goal };
	}
	Member support(uint32_t guid, int32_t x, int32_t y, int32_t goal = -1) {
		return { guid, x, y, false, goal };
	}
	bool anyone(size_t, size_t) {
		return true;
	}

	// Which body (index) the member with this guid got, or -1.
	int32_t bodyOf(const std::vector<Member> &members, const std::vector<Task> &tasks, uint32_t guid) {
		int32_t body = -1;
		for (const auto &t : tasks) {
			if (members[t.member].guid == guid) {
				EXPECT_EQ(body, -1) << "one body each";
				body = static_cast<int32_t>(t.body);
			}
		}
		return body;
	}
}

TEST(BotPartyLootTest, TheClosestBotTakesTheBody) {
	// The sorcerer is 2 tiles from it, the knight 6.
	const std::vector<Member> team { leader(0, 0), support(MS, 8, 0) };
	const auto tasks = share(team, { { 6, 0 } }, anyone);
	EXPECT_EQ(tasks.size(), 1);
	EXPECT_EQ(bodyOf(team, tasks, MS), 0);
}

TEST(BotPartyLootTest, TheLeaderGoesOnlyWhenItIsClearlyCloser) {
	const std::vector<Member> even { leader(0, 0), support(ED, 6, 0) };
	EXPECT_EQ(bodyOf(even, share(even, { { 3, 0 } }, anyone), ED), 0);
	const std::vector<Member> oneCloser { leader(0, 0), support(ED, 7, 0) };
	EXPECT_EQ(bodyOf(oneCloser, share(oneCloser, { { 3, 0 } }, anyone), ED), 0);
	const std::vector<Member> twoCloser { leader(0, 0), support(ED, 8, 0) };
	EXPECT_EQ(bodyOf(twoCloser, share(twoCloser, { { 3, 0 } }, anyone), EK), 0);
}

TEST(BotPartyLootTest, EqualSupportsAlwaysTheSameOneWhateverTheOrder) {
	const std::vector<Member> a { support(MS, 0, 0), support(ED, 6, 0) };
	const std::vector<Member> b { support(ED, 6, 0), support(MS, 0, 0) };
	EXPECT_EQ(bodyOf(a, share(a, { { 3, 0 } }, anyone), ED), 0);
	EXPECT_EQ(bodyOf(b, share(b, { { 3, 0 } }, anyone), ED), 0);
}

TEST(BotPartyLootTest, FourBotsAndFourBodiesEverybodyGetsAnotherOne) {
	const std::vector<Member> team { leader(0, 0), support(ED, 10, 0), support(MS, 0, 10), support(RP, 10, 10) };
	const std::vector<Body> bodies { { 7, 7 }, { 3, 0 }, { 10, 3 }, { 0, 7 } };
	const auto tasks = share(team, bodies, anyone);
	EXPECT_EQ(tasks.size(), 4);
	EXPECT_EQ(bodyOf(team, tasks, EK), 1);
	EXPECT_EQ(bodyOf(team, tasks, ED), 2);
	EXPECT_EQ(bodyOf(team, tasks, MS), 3);
	EXPECT_EQ(bodyOf(team, tasks, RP), 0);
}

TEST(BotPartyLootTest, OneBodyFourBotsOneGoes) {
	const std::vector<Member> team { leader(0, 0), support(ED, 2, 2), support(MS, 3, 1), support(RP, 1, 3) };
	EXPECT_EQ(share(team, { { 5, 5 } }, anyone).size(), 1);
}

TEST(BotPartyLootTest, ABodySomebodyWalksToIsNotTakenOver) {
	const std::vector<Member> team { leader(0, 0), support(MS, 9, 0, 0), support(ED, 5, 0) };
	EXPECT_TRUE(share(team, { { 4, 0 } }, anyone).empty());
}

TEST(BotPartyLootTest, ABodyBesideATakenOneWaitsAndIsFreeAfterThatWalk) {
	const std::vector<Body> bodies { { 5, 0 }, { 6, 1 } };
	const std::vector<Member> busy { support(MS, 2, 0, 0), support(ED, 9, 1) };
	EXPECT_TRUE(share(busy, bodies, anyone).empty());
	const std::vector<Member> done { support(MS, 4, 0), support(ED, 9, 1) };
	EXPECT_EQ(share(done, { bodies[1] }, anyone).size(), 1);
}

TEST(BotPartyLootTest, ABusyBotThatGetsThereSoonerKeepsTheNextBody) {
	// MS walks 1 tile to the first body, then 3 to the second; ED would need 7.
	const std::vector<Body> bodies { { 1, 0 }, { 4, 0 } };
	const std::vector<Member> team { support(MS, 0, 0, 0), support(ED, 11, 0) };
	EXPECT_TRUE(share(team, bodies, anyone).empty());
	// It may not take the second one: ED goes.
	const auto tasks = share(team, bodies, [](size_t m, size_t b) { return m != 0 || b != 1; });
	EXPECT_EQ(bodyOf(team, tasks, ED), 1);
	// ED is as close: it goes.
	const std::vector<Member> close { support(MS, 0, 0, 0), support(ED, 8, 0) };
	EXPECT_EQ(bodyOf(close, share(close, bodies, anyone), ED), 1);
}

TEST(BotPartyLootTest, WhoCouldNotReachABodyLeavesItToTheNextOne) {
	const std::vector<Member> team { leader(0, 0), support(MS, 7, 0), support(ED, 9, 0) };
	const auto tasks = share(team, { { 5, 0 } }, [](size_t m, size_t) { return m != 1; });
	EXPECT_EQ(bodyOf(team, tasks, ED), 0);
}

TEST(BotPartyLootTest, NobodyMayNobodyGoes) {
	const std::vector<Member> team { leader(0, 0), support(MS, 7, 0) };
	EXPECT_TRUE(share(team, { { 5, 0 } }, [](size_t, size_t) { return false; }).empty());
	EXPECT_TRUE(share(team, {}, anyone).empty());
	EXPECT_TRUE(share({}, { { 5, 0 } }, anyone).empty());
}

TEST(BotPartyLootTest, TheLeaderWaitsForTheOthersButNotForEver) {
	Hold h;
	int64_t now = 100000;
	int64_t waited = 0;
	for (; h.update(false, false, true, now); now += 100) {
		waited += 100;
	}
	EXPECT_EQ(waited, HOLD_MAX_MS) << waited;
	// Not again at once ...
	EXPECT_FALSE(h.update(false, false, true, now + 1000));
	EXPECT_FALSE(h.update(false, false, true, now + HOLD_REST_MS - 200));
	// ... but after a rest,
	EXPECT_TRUE(h.update(false, false, true, now + HOLD_REST_MS));
}

TEST(BotPartyLootTest, AFightGivesTheLeaderItsWaitingTimeBackAndEndsTheWait) {
	Hold h;
	int64_t now = 100000;
	for (; h.update(false, false, true, now); now += 100) { }
	EXPECT_FALSE(h.update(true, true, true, now + 100));
	EXPECT_TRUE(h.update(false, false, true, now + 200));
}

TEST(BotPartyLootTest, TheLeaderSOwnWalkAlwaysCountsAndCostsNothing) {
	Hold h;
	int64_t now = 100000;
	for (int i = 0; i < 100; ++i, now += 100) {
		EXPECT_TRUE(h.update(false, true, true, now));
	}
	EXPECT_EQ(h.usedMs, 0);
	EXPECT_TRUE(h.update(false, false, true, now));
	EXPECT_FALSE(h.update(false, false, false, now + 100));
}

TEST(BotPartyLootTest, APauseBetweenTwoLooksDoesNotUseUpTheWaitingTime) {
	Hold h;
	EXPECT_TRUE(h.update(false, false, true, 100000));
	EXPECT_TRUE(h.update(false, false, true, 108000));
	EXPECT_EQ(h.usedMs, HOLD_STEP_MS);
}

TEST(BotPartyLootTest, WhoMayWalkBetweenTwoFights) {
	const Situation quiet;
	EXPECT_EQ(hinder({ .leader = true }, quiet), End::Count);
	EXPECT_EQ(hinder({ .toLeader = LEASH }, quiet), End::Count);
	EXPECT_EQ(hinder({ .toLeader = LEASH + 1 }, quiet), End::Far);
	EXPECT_EQ(hinder({ .separated = true }, quiet), End::Far);
	EXPECT_EQ(hinder({ .hit = true }, quiet), End::Hit);
	EXPECT_EQ(hinder({ .unsettled = true }, quiet), End::Floor);
	EXPECT_EQ(hinder({ .able = false }, quiet), End::Unable);
	EXPECT_EQ(hinder({ .leader = true }, { .retreat = true }), End::Retreat);
}

TEST(BotPartyLootTest, WhoMayWalkInAFightOnlyTheOnesThatKeepTheirDistance) {
	const Situation fight { .combat = true };
	EXPECT_EQ(hinder({ .leader = true }, fight), End::Fight);
	EXPECT_EQ(hinder({}, fight), End::Fight);
	EXPECT_EQ(hinder({ .caster = true }, fight), End::Count);
	EXPECT_EQ(hinder({ .caster = true, .hit = true }, fight), End::Hit);
}

TEST(BotPartyLootTest, TheHealerStaysWhereItCanHealTheLeader) {
	const Walker druid { .caster = true, .healer = true };
	EXPECT_EQ(hinder(druid, {}), End::Count);
	EXPECT_EQ(hinder(druid, { .hurt = true }), End::Heal);
	EXPECT_EQ(hinder({ .healer = true, .toLeader = HEAL_REACH + 1 }, {}), End::Heal);
	EXPECT_EQ(hinder({ .healer = true, .seesLeader = false }, {}), End::Heal);
	EXPECT_FALSE(inReach(druid, {}, 3, HEAL_REACH + 1, 7));
	EXPECT_TRUE(inReach({ .caster = true }, {}, 3, HEAL_REACH + 1, 7));
}

TEST(BotPartyLootTest, HowFarABotGoesForABody) {
	const Situation fight { .combat = true };
	EXPECT_TRUE(inReach({}, {}, 7, LEASH, 7));
	EXPECT_FALSE(inReach({}, {}, 8, LEASH, 7));
	EXPECT_FALSE(inReach({}, {}, 5, LEASH + 1, 7));
	EXPECT_TRUE(inReach({ .leader = true }, {}, 7, 20, 7));
	// In a fight: beside a body it opens it in passing, further than a few steps it stays.
	EXPECT_FALSE(inReach({ .caster = true }, fight, 1, 3, 7));
	EXPECT_TRUE(inReach({ .caster = true }, fight, FIGHT_REACH, 3, 7));
	EXPECT_FALSE(inReach({ .caster = true }, fight, FIGHT_REACH + 1, 3, 7));
}
