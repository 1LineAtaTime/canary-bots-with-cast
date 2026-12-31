#include "pch.hpp"

#include "creatures/players/bot/bot_runawaycore.hpp"

#include <gtest/gtest.h>

namespace {
	using namespace botrunaway;
	using ChaseRun = botrunaway::Run; // `Run` alone is testing::Test::Run() inside a test

	// A run whose target `id` has been out of reach since `since`.
	ChaseRun lost(uint32_t id, bool fleeing, int64_t since) {
		ChaseRun r;
		observe(r, id, 100, false, fleeing, since);
		return r;
	}

	// One tick every 100 ms up to and including `end`.
	void watch(ChaseRun &r, int64_t &now, int64_t end, bool canHit) {
		while (now < end) {
			now += 100;
			observe(r, r.target, r.hp, canHit, r.fleeing, now);
		}
	}

	// Steps after the target for `ms`, one tick every 100 ms; `hurtEvery` = ticks between two hits (0 = none).
	void follow(ChaseRun &r, int64_t &now, int64_t ms, int hurtEvery) {
		for (int64_t end = now + ms, tick = 1; now < end; ++tick) {
			now += 100;
			const bool hurt = hurtEvery > 0 && tick % hurtEvery == 0;
			observe(r, r.target, r.hp - (hurt ? 1 : 0), false, true, now);
			if (finishCheck(r, { .dist = 5 }) != Finish::Go) {
				return;
			}
			spendFinish(r, now);
		}
	}
}

TEST(BotRunawayTest, ARunningTargetIsFollowedOnlyWhileThatIsSafe) {
	const ChaseRun r = lost(1, true, 1000);
	EXPECT_EQ(finishCheck(r, { .dist = 5 }), Finish::Go);
	EXPECT_EQ(finishCheck(r, { .threats = 1, .dist = 5 }), Finish::Go);
	EXPECT_EQ(finishCheck(r, { .threats = 2, .dist = 5 }), Finish::Threats);
	EXPECT_EQ(finishCheck(r, { .hpPct = 59, .dist = 5 }), Finish::Health);
	EXPECT_EQ(finishCheck(r, { .kiting = true, .dist = 5 }), Finish::Kiting);
	EXPECT_EQ(finishCheck(r, { .dist = 8 }), Finish::Range);
	EXPECT_EQ(finishCheck(r, { .dist = 5, .wpDist = 13 }), Finish::Drift);
}

TEST(BotRunawayTest, OneThatDoesNotRunOrCanBeHitIsNotFollowed) {
	EXPECT_EQ(finishCheck(lost(1, false, 1000), { .dist = 5 }), Finish::NotNeeded);
	ChaseRun r = lost(1, true, 1000);
	observe(r, 1, 100, true, true, 1100);
	EXPECT_EQ(finishCheck(r, { .dist = 3 }), Finish::NotNeeded);
}

TEST(BotRunawayTest, FollowingEndsAfter4SWithoutHurtingIt12SInAll) {
	int64_t now = 1000;
	ChaseRun dry = lost(1, true, now);
	follow(dry, now, 60000, 0);
	EXPECT_EQ(finishCheck(dry, { .dist = 5 }), Finish::Spent);
	EXPECT_TRUE(dry.finishMs >= FINISH_DRY_MS && dry.finishMs < FINISH_DRY_MS + 200);

	now = 1000;
	ChaseRun wet = lost(1, true, now);
	follow(wet, now, 60000, 20);
	EXPECT_EQ(finishCheck(wet, { .dist = 5 }), Finish::Spent);
	EXPECT_TRUE(wet.finishMs >= FINISH_MAX_MS && wet.finishMs < FINISH_MAX_MS + 200);

	// Another target starts with a full budget.
	observe(wet, 2, 100, false, true, now);
	EXPECT_EQ(finishCheck(wet, { .dist = 5 }), Finish::Go);
}

TEST(BotRunawayTest, TheBudgetCountsOnlyTheTicksSpentOnIt) {
	int64_t now = 1000;
	ChaseRun r = lost(1, true, now);
	follow(r, now, 2000, 0);
	watch(r, now, now + 30000, false); // blocked meanwhile
	EXPECT_EQ(finishCheck(r, { .dist = 5 }), Finish::Go);
	spendFinish(r, now);
	EXPECT_TRUE(r.finishMs > 1000 && r.finishMs <= 2000);
	endFinish(r);
	EXPECT_EQ(finishCheck(r, { .dist = 5 }), Finish::Spent) << "no way to it";
}

TEST(BotRunawayTest, ATargetOutOfReachIsChangedAfter15SAndNotAgainFor3S) {
	ChaseRun r = lost(1, false, 10000);
	EXPECT_FALSE(switchDue(r, 11499));
	EXPECT_TRUE(switchDue(r, 11500));
	r.scannedMs = 11500;
	EXPECT_FALSE(switchDue(r, 11799)) << "looks again after 300 ms";
	EXPECT_TRUE(switchDue(r, 11800));

	EXPECT_FALSE(noteSwitch(r, 2, 11800));
	observe(r, 2, 100, false, false, 11800);
	EXPECT_FALSE(switchDue(r, 14700));
	EXPECT_TRUE(switchDue(r, 14800));
	noteKill(r);
	observe(r, 3, 100, false, false, 12000);
	EXPECT_TRUE(switchDue(r, 13500)) << "a kill lifts the wait";
}

TEST(BotRunawayTest, OneThatWasHitOrStayedInReachForASecondIsKept) {
	int64_t now = 10000;
	ChaseRun hurt = lost(1, false, now);
	watch(hurt, now, 11300, false);
	observe(hurt, 1, 100, true, false, 11400);
	observe(hurt, 1, 60, false, false, 11500);
	EXPECT_FALSE(switchDue(hurt, 12900));
	EXPECT_TRUE(switchDue(hurt, 13000));

	now = 10000;
	ChaseRun back = lost(1, false, now);
	watch(back, now, 11000, false);
	watch(back, now, 12100, true);
	observe(back, 1, 100, false, false, 12200);
	EXPECT_FALSE(switchDue(back, 13600));
	EXPECT_TRUE(switchDue(back, 13700));
}

TEST(BotRunawayTest, AGlimpseOfItDoesNotStartTheWaitOver) {
	int64_t now = 10000;
	ChaseRun r = lost(1, true, now);
	watch(r, now, 11300, false);
	observe(r, 1, 100, true, true, 11400);
	EXPECT_FALSE(switchDue(r, 11600)) << "not while it can be hit";
	observe(r, 1, 100, false, true, 11600);
	EXPECT_TRUE(switchDue(r, 11600));
}

TEST(BotRunawayTest, TheOneLeftBehindIsTheLastChoiceFor5S) {
	ChaseRun r = lost(1, true, 10000);
	EXPECT_FALSE(noteSwitch(r, 2, 12000));
	EXPECT_TRUE(isDropped(r, 1, 16999) && !isDropped(r, 1, 17000) && !isDropped(r, 2, 12500));
	observe(r, 2, 100, false, false, 12100);
	EXPECT_TRUE(noteSwitch(r, 1, 15100)) << "straight back is counted";
}

TEST(BotRunawayTest, ABenchedOneComesBackAfter7S) {
	ChaseRun r;
	bench(r, 7, 1000);
	EXPECT_TRUE(isBenched(r, 7, 7999) && !isBenched(r, 7, 8000) && !isBenched(r, 8, 2000));
	bench(r, 8, 2000);
	bench(r, 9, 3000);
	EXPECT_TRUE(isBenched(r, 7, 3500) && isBenched(r, 8, 3500) && isBenched(r, 9, 3500)) << "several at once";
}

TEST(BotRunawayTest, OnePickedAgainLaterStartsFromZero) {
	ChaseRun r = lost(1, true, 1000);
	endFinish(r);
	observe(r, 1, 100, false, true, 5000);
	EXPECT_TRUE(!switchDue(r, 5100) && finishCheck(r, { .dist = 5 }) == Finish::Go);
}

TEST(BotRunawayTest, AKiteDoublesTheWaitForDamageAndFor5SAfterIt) {
	ChaseRun r;
	EXPECT_EQ(stuckLimit(r, 10000, false, 1000), 10000);
	EXPECT_EQ(stuckLimit(r, 10000, true, 2000), 20000);
	EXPECT_EQ(stuckLimit(r, 10000, false, 6900), 20000);
	EXPECT_EQ(stuckLimit(r, 10000, false, 7000), 10000);
}
