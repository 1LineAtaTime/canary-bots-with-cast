#include "pch.hpp"

#include <gtest/gtest.h>

#include "game/scheduling/step_latency.hpp"

TEST(StepLatencyTest, PercentilesOfTheStepsSinceTheLastCall) {
	StepLatency::take();
	for (int64_t ms = 1; ms <= 100; ++ms) {
		StepLatency::add(ms * 1000);
	}
	const auto summary = StepLatency::take();
	EXPECT_EQ(summary.steps, 100);
	EXPECT_TRUE(std::abs(summary.p50Ms - 51.0) < 1.1);
	EXPECT_TRUE(std::abs(summary.p95Ms - 95.0) < 1.1);
	EXPECT_EQ(summary.maxMs, 100.0);
	EXPECT_EQ(StepLatency::take().steps, 0);
}

TEST(StepLatencyTest, AStepCountsFromThePacketOrFromWhenTheCharacterMayMove) {
	StepLatency::take();
	PendingStep step;
	step.requested(StepLatency::nowUs() - 40000, -500); // arrived 40 ms ago, the character stood still for longer
	step.sent(0);
	const auto late = StepLatency::take();
	EXPECT_EQ(late.steps, 1);
	EXPECT_TRUE(late.maxMs >= 40.0 && late.maxMs < 400.0);

	step.requested(StepLatency::nowUs() - 5000000, -40); // could only move 40 ms ago: the wait before that is the walk
	step.sent(0);
	const auto waited = StepLatency::take();
	EXPECT_TRUE(waited.maxMs >= 39.0 && waited.maxMs < 400.0);

	step.requested(StepLatency::nowUs() - 40000, 200); // still 200 ms to wait: not late at all
	step.sent(0);
	EXPECT_EQ(StepLatency::take().maxMs, 0.0);
}

TEST(StepLatencyTest, OnlyStepsThatWereAskedForCount) {
	StepLatency::take();
	PendingStep step;
	step.sent(0); // pushed by somebody
	step.requested(StepLatency::nowUs(), 0);
	step.cancelled();
	step.sent(0);
	step.requested(StepLatency::nowUs() - 6000000, -9000); // stood in front of a wall, walked much later
	step.sent(0);
	EXPECT_EQ(StepLatency::take().steps, 0);
}

TEST(StepLatencyTest, TheNextStepOfALongWalkIsDueByItself) {
	StepLatency::take();
	PendingStep step;
	step.requested(StepLatency::nowUs(), 0);
	step.sent(300);
	step.sent(0);
	step.sent(0);
	EXPECT_EQ(StepLatency::take().steps, 2);
}
