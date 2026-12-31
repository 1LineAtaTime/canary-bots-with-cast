#include "pch.hpp"

#include "creatures/players/bot/bot_fleecore.hpp"

#include <gtest/gtest.h>

namespace {
	using namespace botflee;

	// Ticks every 500 ms until the flee ends or `until` is reached.
	End run(Watch &watch, int64_t &now, int64_t until, bool inView) {
		while (now < until) {
			now += 500;
			if (const auto end = watch.tick(now, inView); end != End::None) {
				return end;
			}
		}
		return End::None;
	}
}

TEST(BotFleeTest, EndsOnceTheAttackerIsOutOfViewFor20S) {
	Watch watch;
	int64_t now = 1000;
	EXPECT_EQ(run(watch, now, 10000, true), End::None);
	const int64_t lost = now + 500; // the first tick without them
	EXPECT_EQ(run(watch, now, 1000000, false), End::OutOfView);
	EXPECT_EQ(now - lost, OUT_OF_VIEW_MS);
}

TEST(BotFleeTest, AnAttackerWhoComesBackStartsThe20SAgain) {
	Watch watch;
	int64_t now = 1000;
	EXPECT_EQ(run(watch, now, now + 19000, false), End::None);
	EXPECT_EQ(run(watch, now, now + 500, true), End::None);
	EXPECT_EQ(run(watch, now, now + 19000, false), End::None);
	EXPECT_EQ(run(watch, now, now + 2000, false), End::OutOfView);
}

TEST(BotFleeTest, NeverLastsLongerThanFiveMinutes) {
	Watch watch;
	int64_t now = 1000;
	const int64_t first = now + 500;
	EXPECT_EQ(run(watch, now, 10000000, true), End::HardCap);
	EXPECT_EQ(now - first, HARD_CAP_MS);
}

TEST(BotFleeTest, APauseInTheTicksStartsANewFlee) {
	Watch watch;
	int64_t now = 1000;
	EXPECT_EQ(run(watch, now, now + 15000, false), End::None);
	now += NEW_FLEE_GAP_MS + 1000; // asleep, or another fight in between
	EXPECT_EQ(watch.tick(now, false), End::None);
	EXPECT_EQ(watch.elapsed(now), 0);
}

TEST(BotFleeTest, WaitsAfterAWalkWithoutAPath) {
	Watch watch;
	int64_t now = 1000;
	EXPECT_EQ(watch.tick(now, true), End::None);
	EXPECT_TRUE(watch.mayWalk(now));
	watch.walkFailed(now);
	EXPECT_FALSE(watch.mayWalk(now + WALK_RETRY_MS - 1));
	EXPECT_TRUE(watch.mayWalk(now + WALK_RETRY_MS));
}
