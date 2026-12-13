#include <gtest/gtest.h>
#include "game/scheduling/serial_save_queue.hpp"

namespace {
struct Character { int xp = 4200; int skill = 10; int charges = 100; int storage = 0; };
using Queue = SerialSaveQueue<std::shared_ptr<Character>>;
}

TEST(BotSaveQueue, SavesSkillsItemsAndStorageWithoutExperienceChanges) {
	Queue queue;
	auto player = std::make_shared<Character>();
	player->skill = 12; player->charges = 90; player->storage = 7;
	auto requested = queue.request(1, player);
	ASSERT_TRUE(requested.start);
	auto work = queue.take(1);
	ASSERT_TRUE(work);
	EXPECT_EQ(work->value->xp, 4200);
	EXPECT_EQ(work->value->skill, 12);
	EXPECT_EQ(work->value->charges, 90);
	EXPECT_EQ(work->value->storage, 7);
	EXPECT_FALSE(queue.finish(1, work->generation, true));
	EXPECT_TRUE(requested.completed.get());
	EXPECT_FALSE(queue.find(1));
}

TEST(BotSaveQueue, OldSaveCannotClearNewGenerationOrStartASecondWriter) {
	Queue queue;
	auto first = queue.request(1, std::make_shared<Character>());
	auto old = queue.take(1);
	auto newer = std::make_shared<Character>(); newer->skill = 50;
	auto second = queue.request(1, newer);
	EXPECT_FALSE(second.start);
	EXPECT_TRUE(queue.finish(1, old->generation, true));
	EXPECT_EQ(first.completed.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
	EXPECT_EQ(queue.find(1).value(), newer);
	auto latest = queue.take(1);
	EXPECT_EQ(latest->value->skill, 50);
	EXPECT_FALSE(queue.finish(1, latest->generation, true));
	EXPECT_TRUE(first.completed.get());
	EXPECT_TRUE(second.completed.get());
}

TEST(BotSaveQueue, FailureRetainsPlayerForReconnectAndGeneralSaveRetry) {
	Queue queue;
	auto player = std::make_shared<Character>();
	std::weak_ptr<Character> weak = player;
	auto first = queue.request(1, player);
	player.reset();
	auto work = queue.take(1);
	EXPECT_FALSE(queue.finish(1, work->generation, false));
	work.reset();
	EXPECT_FALSE(first.completed.get());
	ASSERT_FALSE(weak.expired());
	auto retained = queue.snapshot();
	ASSERT_EQ(retained.size(), 1);
	auto retry = queue.request(1, retained.front());
	EXPECT_TRUE(retry.start);
	auto next = queue.take(1);
	EXPECT_FALSE(queue.finish(1, next->generation, true));
	EXPECT_TRUE(retry.completed.get());
}

TEST(BotSaveQueue, FailedOlderGenerationImmediatelyProcessesNewerRequest) {
	Queue queue;
	queue.request(1, std::make_shared<Character>());
	auto old = queue.take(1);
	auto latest = queue.request(1, std::make_shared<Character>());
	EXPECT_TRUE(queue.finish(1, old->generation, false));
	auto next = queue.take(1);
	EXPECT_FALSE(queue.finish(1, next->generation, true));
	EXPECT_TRUE(latest.completed.get());
}

TEST(BotSaveQueue, SeparateCharactersCanSaveIndependently) {
	Queue queue;
	EXPECT_TRUE(queue.request(1, std::make_shared<Character>()).start);
	EXPECT_TRUE(queue.request(2, std::make_shared<Character>()).start);
	ASSERT_TRUE(queue.take(1)); ASSERT_TRUE(queue.take(2));
	EXPECT_EQ(queue.snapshot().size(), 2);
}

namespace {
using Rotation = ProgressRotation<Character, std::pair<int, int>>;
}

TEST(BotSaveQueue, ProgressRotationIsBoundedAndFairWhenRosterOrderChanges) {
	Rotation rotation;
	const auto now = Rotation::Clock::time_point {};
	auto a = std::make_shared<Character>();
	auto b = std::make_shared<Character>();
	auto c = std::make_shared<Character>();
	const Rotation::Sample first { 1, a, { 120, 11 } };
	const Rotation::Sample second { 2, b, { 200, 10 } };
	const Rotation::Sample third { 3, c, { 300, 10 } };

	EXPECT_EQ(rotation.next({ third, second, first }, now), a);
	EXPECT_EQ(rotation.next({ first, third, second }, now + std::chrono::seconds(1)), b);
	// Even if the first player is due again, the third still gets a turn.
	EXPECT_EQ(rotation.next({ first, second, third }, now + std::chrono::seconds(60)), c);
	EXPECT_EQ(rotation.next({ third, second, first }, now + std::chrono::seconds(61)), a);
}

TEST(BotSaveQueue, OnlyCommittedProgressIsCleanAndFailedWorkCanRetry) {
	Rotation rotation;
	const auto now = Rotation::Clock::time_point {};
	auto player = std::make_shared<Character>();
	const Rotation::Sample sample { 1, player, { 4200, 10 } };
	ASSERT_EQ(rotation.next({ sample }, now), player);
	EXPECT_FALSE(rotation.next({ sample }, now + Rotation::cooldown - std::chrono::milliseconds(1)));
	EXPECT_EQ(rotation.next({ sample }, now + Rotation::cooldown), player);
	rotation.committed(1, player, sample.progress, now + std::chrono::seconds(61));
	const auto later = now + std::chrono::seconds(121);
	EXPECT_FALSE(rotation.next({ sample }, later));
	EXPECT_EQ(rotation.next({ { 1, player, { 4200, 11 } } }, later), player);
	// The global save and the periodic check use the same baseline.
	rotation.committed(1, player, { 4800, 11 }, later);
	EXPECT_EQ(rotation.next({ { 1, player, { 4200, 11 } } }, later + std::chrono::minutes(1)), player);
}

TEST(BotSaveQueue, ReplacementAvatarNeverInheritsACommitOrCooldown) {
	Rotation rotation;
	const auto now = Rotation::Clock::time_point {};
	auto old = std::make_shared<Character>();
	std::weak_ptr<Character> lifetime = old;
	auto replacement = std::make_shared<Character>();
	rotation.committed(1, old, { 4200, 10 }, now);
	EXPECT_EQ(rotation.next({ { 1, replacement, { 4200, 10 } } }, now), replacement);
	old.reset();
	EXPECT_TRUE(lifetime.expired());
	EXPECT_FALSE(rotation.next({}, now));
}

TEST(BotSaveQueue, FailedEntriesDoNotSaturateWorkerBudget) {
	Queue queue;
	const auto first = queue.request(1, std::make_shared<Character>());
	ASSERT_TRUE(first.start);
	EXPECT_EQ(queue.running(), 1U);
	const auto work = queue.take(1);
	ASSERT_TRUE(work);
	EXPECT_FALSE(queue.finish(1, work->generation, false));
	EXPECT_EQ(queue.running(), 0U);
	EXPECT_TRUE(queue.find(1));
	EXPECT_TRUE(queue.request(1, std::make_shared<Character>()).start);
	EXPECT_EQ(queue.running(), 1U);
}

TEST(BotSaveQueue, UncommittedComponentsAndRetainedFailuresCannotHideAtConstantExperience) {
	Rotation rotation;
	const auto now = Rotation::Clock::time_point {};
	auto player = std::make_shared<Character>();
	Rotation::Sample sample { 1, player, { 4200, 10 } };
	rotation.committed(1, player, sample.progress, now);
	const auto due = now + Rotation::cooldown;
	EXPECT_FALSE(rotation.next({ sample }, due));
	sample.pendingChanges = true;
	EXPECT_EQ(rotation.next({ sample }, due), player);
	// Failure leaves the component dirty. Do not spin or wait for new XP.
	EXPECT_FALSE(rotation.next({ sample }, due + Rotation::tick));
	EXPECT_EQ(rotation.next({ sample }, due + Rotation::cooldown), player);
	rotation.committed(1, player, sample.progress, due + Rotation::cooldown);
	sample.pendingChanges = false;
	EXPECT_FALSE(rotation.next({ sample }, due + Rotation::cooldown * 2));
}

TEST(BotSaveQueue, SelectionStaysBoundedAcrossHundredBusyAvatarsAndAStalledDispatcher) {
	static_assert(Rotation::tick >= std::chrono::milliseconds(250));
	static_assert(Rotation::cooldown >= std::chrono::seconds(30));
	Rotation rotation;
	std::vector<Rotation::Sample> roster;
	for (uint32_t id = 1; id <= 100; ++id) {
		roster.push_back({ id, std::make_shared<Character>(), { 4200, 10 } });
	}

	auto now = Rotation::Clock::time_point {};
	for (size_t round = 0; round < 2; ++round) {
		const auto start = now;
		for (size_t i = 0; i < roster.size(); ++i) {
			const auto chosen = rotation.next(roster, now);
			ASSERT_EQ(chosen, roster[i].player);
			rotation.committed(roster[i].guid, chosen, roster[i].progress, now);
			now += Rotation::tick;
		}
		EXPECT_LE(now - start, std::chrono::seconds(30));
		EXPECT_FALSE(rotation.next(roster, now));
		// All become dirty during a stall. Resume one per tick, with no burst.
		now += std::chrono::minutes(2);
		for (auto &sample : roster) ++sample.progress.first;
	}
}

TEST(BotSaveQueue, CommitAcknowledgesCapturedValueAndNeverHidesLaterGainsOrLosses) {
	Rotation rotation;
	auto now = Rotation::Clock::time_point {};
	auto player = std::make_shared<Character>();
	Rotation::Sample sample { 7, player, { 4200, 10 } };
	ASSERT_EQ(rotation.next({ sample }, now), player);
	const auto captured = sample.progress;
	sample.progress.first = 5200;
	now += std::chrono::seconds(2);
	rotation.committed(7, player, captured, now);
	EXPECT_FALSE(rotation.next({ sample }, now + Rotation::cooldown - Rotation::tick));
	now += Rotation::cooldown;
	EXPECT_EQ(rotation.next({ sample }, now), player);
	rotation.committed(7, player, sample.progress, now);
	sample.progress.first = 5100;
	EXPECT_EQ(rotation.next({ sample }, now + Rotation::cooldown), player);
}
