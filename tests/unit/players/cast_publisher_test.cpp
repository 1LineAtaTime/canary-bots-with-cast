#include "pch.hpp"

#include <boost/ut.hpp>

#include "lib/logging/in_memory_logger.hpp"

#include "creatures/players/cast/cast_publisher.hpp"

#include <deque>
#include <map>

using namespace boost::ut;

namespace {
	// Controllable persistence: writes stay pending until the test completes them,
	// in any order and with any result, standing in for a slow or failing database.
	class FakeCastTable {
	public:
		struct Pending {
			CastPublisher::Operation operation;
			std::function<void(bool)> done;
		};

		CastPublisher::Executor executor() {
			return [this](const CastPublisher::Operation &operation, std::function<void(bool)> done) {
				++writes;
				pending.push_back({ operation, std::move(done) });
			};
		}

		// Finishes the oldest pending write. On success it is applied to the table.
		void complete(bool success = true) {
			if (pending.empty()) {
				expect(false) << "complete() with no pending write";
				return;
			}
			auto write = std::move(pending.front());
			pending.pop_front();
			if (success) {
				if (write.operation.publish) {
					rows[write.operation.guid] = write.operation.name;
				} else {
					rows.erase(write.operation.guid);
				}
			}
			write.done(success);
		}

		CastPublisher::Scheduler scheduler() {
			return [this](uint32_t delayMs, std::function<void()> task) {
				timers.push_back({ delayMs, std::move(task) });
			};
		}

		// Fires the oldest pending retry timer.
		void fireTimer() {
			if (timers.empty()) {
				expect(false) << "fireTimer() with no pending timer";
				return;
			}
			auto timer = std::move(timers.front());
			timers.pop_front();
			timer.second();
		}

		void drain() {
			while (!pending.empty()) {
				complete();
			}
		}

		bool listed(uint32_t guid) const {
			return rows.contains(guid);
		}

		std::deque<Pending> pending;
		std::map<uint32_t, std::string> rows;
		std::deque<std::pair<uint32_t, std::function<void()>>> timers;
		size_t writes = 0;
	};
} // namespace

suite<"cast_publisher"> castPublisherTest = [] {
	// CastPublisher logs failed writes through g_logger(): give it the test logger (as networkmessage_test).
	di::extension::injector<> injector {};
	DI::setTestContainer(&InMemoryLogger::install(injector));

	test("StartThenStopListsAndWithdrawsTheCast") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());

		publisher.publish(7, "Caster");
		table.drain();
		expect(table.listed(7));
		expect(eq(table.rows[7], std::string("Caster")));

		publisher.unpublish(7);
		table.drain();
		expect(!table.listed(7));
		expect(eq(publisher.pendingCount(), 0u));
	};

	test("DelayedDeleteOfOldSessionKeepsTheNewCast") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());
		publisher.publish(7, "Caster");
		table.drain();

		// Abrupt disconnect: the DELETE is slow. The player reconnects and casts again.
		publisher.unpublish(7);
		publisher.publish(7, "Caster");

		// Only one write per character is in flight: the new UPSERT waits for the DELETE.
		expect(eq(table.pending.size(), 1u) >> fatal);
		expect(!table.pending.front().operation.publish);
		table.complete();
		expect(!table.listed(7));

		expect(eq(table.pending.size(), 1u) >> fatal);
		expect(table.pending.front().operation.publish);
		table.drain();
		expect(table.listed(7));
		expect(eq(publisher.pendingCount(), 0u));
	};

	test("LatestRequestWinsAndIntermediateStatesAreSkipped") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());

		publisher.publish(7, "Caster");
		publisher.unpublish(7);
		publisher.publish(7, "Caster");
		publisher.unpublish(7);

		table.drain();
		expect(!table.listed(7));
		// First UPSERT, then only the newest state (DELETE): the middle requests coalesce.
		expect(eq(table.writes, 2u));
		expect(eq(publisher.pendingCount(), 0u));
	};

	test("RepeatedStopsNeverRemoveALaterCast") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());

		// release() and a later logout both stop, then the character casts again.
		publisher.unpublish(7);
		publisher.unpublish(7);
		publisher.publish(7, "Caster");
		table.drain();
		expect(table.listed(7));
	};

	test("FailedDeleteIsRetriedWithTheNewestStateOnly") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());
		publisher.publish(7, "Caster");
		table.drain();

		publisher.unpublish(7);
		publisher.publish(7, "Caster");
		table.complete(false); // the old DELETE fails; it must not be retried after the new start

		expect(eq(table.pending.size(), 1u) >> fatal);
		expect(table.pending.front().operation.publish);
		table.drain();
		expect(table.listed(7));
	};

	test("FailedStopIsRetriedUntilItSucceeds") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());
		publisher.publish(7, "Caster");
		table.drain();

		publisher.unpublish(7);
		table.complete(false);
		expect(eq(table.pending.size(), 1u) >> fatal);
		expect(!table.pending.front().operation.publish);
		table.complete();
		expect(!table.listed(7));
		expect(eq(publisher.pendingCount(), 0u));
	};

	test("FailedDeleteIsReconciledOnceTheDatabaseIsBack") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());
		publisher.publish(7, "Caster");
		table.drain();

		// Abrupt disconnect while the database is down: every immediate attempt fails.
		publisher.unpublish(7);
		for (uint8_t attempt = 0; attempt < CastPublisher::kMaxAttempts; ++attempt) {
			expect(eq(table.pending.size(), 1u) >> fatal);
			table.complete(false);
		}
		// The intent is kept and retried later instead of being dropped.
		expect(table.pending.empty());
		expect(eq(table.timers.size(), 1u) >> fatal);
		expect(eq(table.timers.front().first, CastPublisher::kRetryBaseDelayMs));
		expect(eq(publisher.pendingCount(), 1u));
		expect(table.listed(7));

		// Still down at the first delayed retry: back off further.
		table.fireTimer();
		expect(eq(table.pending.size(), 1u) >> fatal);
		expect(!table.pending.front().operation.publish);
		table.complete(false);
		expect(eq(table.timers.size(), 1u) >> fatal);
		expect(eq(table.timers.front().first, CastPublisher::kRetryBaseDelayMs * 2));

		// The database is back: the stale row goes away and nothing is left pending.
		table.fireTimer();
		table.complete();
		expect(!table.listed(7));
		expect(table.timers.empty());
		expect(eq(publisher.pendingCount(), 0u));
	};

	test("NewCastDuringBackoffIsWrittenAtOnceAndTheOldRetryIsDropped") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());
		publisher.publish(7, "Caster");
		table.drain();

		publisher.unpublish(7);
		for (uint8_t attempt = 0; attempt < CastPublisher::kMaxAttempts; ++attempt) {
			table.complete(false);
		}
		expect(eq(table.timers.size(), 1u) >> fatal);

		// Reconnect + /cast on while the old DELETE waits for its retry.
		publisher.publish(7, "Caster");
		expect(eq(table.pending.size(), 1u) >> fatal);
		expect(table.pending.front().operation.publish);

		// The old retry fires while the new UPSERT is still running: no second write.
		const size_t writesBefore = table.writes;
		table.fireTimer();
		expect(eq(table.writes, writesBefore));
		expect(eq(table.pending.size(), 1u) >> fatal);

		table.complete();
		expect(table.listed(7));
		expect(table.pending.empty());
		expect(table.timers.empty());
		expect(eq(publisher.pendingCount(), 0u));
	};

	test("RetryDelayDoublesUpToTheCap") = [] {
		expect(eq(CastPublisher::retryDelayMs(0), CastPublisher::kRetryBaseDelayMs));
		expect(eq(CastPublisher::retryDelayMs(1), CastPublisher::kRetryBaseDelayMs * 2));
		expect(eq(CastPublisher::retryDelayMs(3), CastPublisher::kRetryBaseDelayMs * 8));
		expect(eq(CastPublisher::retryDelayMs(100), CastPublisher::kRetryMaxDelayMs));
	};

	test("DifferentCharactersDoNotWaitOnEachOther") = [] {
		FakeCastTable table;
		CastPublisher publisher(table.executor(), table.scheduler());

		publisher.publish(7, "First");
		publisher.publish(8, "Second");
		expect(eq(table.pending.size(), 2u));
		table.drain();
		expect(table.listed(7));
		expect(table.listed(8));
	};
};
