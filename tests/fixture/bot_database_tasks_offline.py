"""Exercise the real SQL worker with a controlled connection and dispatcher."""

import os
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
STUBS = r"""
#include <atomic>
#include <cassert>
#include <chrono>
#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <string>

using DBResult_ptr = std::shared_ptr<int>;
static std::latch connecting(1), releaseConnection(1);
static std::atomic<int> connections = 0;
static std::atomic<int> queries = 0;
static std::atomic<bool> available = false;
static std::latch writingOld(1), releaseOld(1), capacity(1), releaseCapacity(1);
static std::atomic<int> oldRuns = 0, latestRuns = 0, clearRuns = 0, permanentRuns = 0;
static std::atomic<int> recoveredRuns = 0;

struct Database {
    bool connect() {
        if (++connections == 1) {
            connecting.count_down();
            releaseConnection.wait();
            return false;
        }
        return available;
    }
    bool executeQuery(const std::string &sql) {
        ++queries;
        if (sql == "old") {
            ++oldRuns;
            writingOld.count_down();
            releaseOld.wait();
            return false;
        }
        if (sql == "full") {
            capacity.count_down();
            releaseCapacity.wait();
        }
        if (sql == "new") ++latestRuns;
        if (sql == "permanent") { ++permanentRuns; return false; }
        if (sql == "recover") ++recoveredRuns;
        if (sql == "DELETE FROM `bot_hunt_danger` WHERE `script_id`=1502") return ++clearRuns == 2;
        if (sql == "after clear") assert(clearRuns == 2);
        assert(sql != "superseded");
        return sql != "fail";
    }
    DBResult_ptr storeQuery(const std::string &, bool &success) {
        ++queries;
        success = true;
        return nullptr;
    }
    bool isConnected() const { return available; }
};

struct Dispatcher {
    void addEvent(std::function<void()> callback, const char *) { callback(); }
};
static Dispatcher &g_dispatcher() { static Dispatcher dispatcher; return dispatcher; }
struct Logger {
    template<class... Args> void warn(const char *, Args...) {}
    template<class... Args> void info(const char *, Args...) {}
    template<class... Args> void error(const char *, Args...) {}
};
static Logger &g_logger() { static Logger logger; return logger; }
"""

SCENARIO = r"""
int main() {
    using namespace std::chrono_literals;
    BotDatabaseTasks worker;
    using Drain = BotDatabaseTasks::DrainResult;
    assert(worker.drain(0ms) == Drain::Complete);
    constexpr int burst = 1200;
    std::atomic<int> failures = 0;
    std::promise<void> allFailed;
    auto failure = [&](const auto &result, bool ok) {
        assert(!ok && !result);
        if (++failures == burst + 1) allFailed.set_value();
    };
    worker.execute("first", failure);
    connecting.wait();
    assert(worker.drain(10ms) == Drain::TimedOut); // Popped from the queue, still in flight.
    for (int i = 0; i < burst; ++i) worker.store("read", failure);
    assert(failures > 0); // Rejected jobs complete while the connection is still blocked.
    worker.executeTracked("queue full");
    assert(worker.drain(10ms) == Drain::TimedOut);
    releaseConnection.count_down();
    assert(worker.drain(1500ms) == Drain::WriteFailed);
    assert(allFailed.get_future().wait_for(1500ms) == std::future_status::ready);
    assert(connections == 1 && queries == 0 && failures == burst + 1);

    available = true;
    std::this_thread::sleep_for(2s);
    std::promise<bool> recovered;
    auto recovery = recovered.get_future();
    worker.execute("after reconnect", [&](const auto &, bool ok) { recovered.set_value(ok); });
    assert(recovery.wait_for(1s) == std::future_status::ready && recovery.get());
    assert(worker.drain(1s) == Drain::WriteFailed); // Reconnect cannot erase a rejected write.
    assert(connections == 2 && queries == 1);
    BotDatabaseTasks healthy;
    healthy.executeTracked("write");
    assert(healthy.drain(1s) == Drain::Complete && queries == 2);
    healthy.executeTracked("fail");
    assert(healthy.drain(1s) == Drain::WriteFailed && queries == 3);

    using Key = BotDatabaseTasks::DangerKey;
    constexpr Key center{1502,100,100,5};
    BotDatabaseTasks pending;
    const auto initial = pending.writeDanger(center, "old");
    assert(initial != 0);
    writingOld.wait();
    pending.writeDanger(center, "superseded");
    assert(pending.writeDanger(center, "new") > initial);
    pending.writeDanger({1502,100,100,3}, "other floor");
    pending.writeDanger({1503,100,100,5}, "other hunt");
    assert(pending.dangerStats().pending == 3);
    releaseOld.count_down();
    assert(pending.drain(1s) == Drain::Complete);
    const auto results = pending.dangerStats();
    assert(oldRuns == 1 && latestRuns == 1);
    assert(results.confirmed == 3 && results.superseded == 2 && results.pending == 0);
    assert(results.retries == 0 && results.failed == 0);

    // Do not block normal jobs or let an older retry erase a post-clear event.
    assert(pending.clearDanger(1502));
    pending.writeDanger(center, "after clear");
    std::promise<bool> ordinary;
    pending.execute("ordinary", [&](const auto &, bool ok) { ordinary.set_value(ok); });
    assert(ordinary.get_future().get());
    assert(pending.drain(1s) == Drain::Complete);
    assert(clearRuns == 2 && pending.dangerStats().confirmed == 5);
    assert(pending.dangerStats().retries == 1);

    BotDatabaseTasks failed;
    failed.writeDanger(center, "permanent");
    assert(failed.drain(10ms) == Drain::TimedOut);
    assert(failed.drain(2s) == Drain::WriteFailed);
    assert(permanentRuns == 3 && failed.dangerStats().retries == 2);
    failed.writeDanger(center, "fresh");
    assert(failed.drain(1s) == Drain::WriteFailed);
    assert(failed.dangerStats().failed == 1 && failed.dangerStats().confirmed == 1);

    BotDatabaseTasks burstWrites;
    burstWrites.writeDanger(center, "full");
    capacity.wait();
    for (uint16_t x=1; x<=255; ++x) burstWrites.writeDanger({1502,x,30,3}, "superseded");
    burstWrites.writeDanger(center, "superseded"); // Replacing a key needs no slot.
    assert(burstWrites.writeDanger({1503,1,30,3}, "rejected") == 0);
    assert(burstWrites.dangerStats().failed == 1);
    assert(burstWrites.clearDanger(0));
    releaseCapacity.count_down();
    assert(burstWrites.drain(1s) == Drain::WriteFailed);
    assert(burstWrites.dangerStats().confirmed == 1);

    BotDatabaseTasks outage;
    available = false;
    outage.writeDanger(center, "recover");
    std::promise<bool> offline;
    outage.execute("offline", [&](const auto &, bool ok) { offline.set_value(ok); });
    assert(!offline.get_future().get());
    assert(outage.dangerStats().retries == 1);
    assert(outage.drain(10ms) == Drain::TimedOut);
    available = true;
    assert(outage.drain(3s) == Drain::Complete);
    assert(outage.dangerStats().confirmed == 1 && recoveredRuns == 1);

    BotDatabaseTasks baseline;
    baseline.retryDangerLoadAt(9);
    assert(baseline.drain(0ms) == Drain::WriteFailed);
    for (int i=0; i<257; ++i) assert(baseline.deferDanger({center, 1, 42, false}) == (i < 256));
    assert(baseline.takeDangerEvents().size() == 256);
    assert(baseline.dangerStats().failed == 1 && baseline.drain(0ms) == Drain::WriteFailed);
}
"""


def main() -> None:
    files = (
        ROOT / "src/database/botdatabasetasks.hpp",
        ROOT / "src/database/botdatabasetasks.cpp",
    )
    worker = "\n".join(
        line
        for path in files
        for line in path.read_text().splitlines()
        if not line.startswith(('#include "', "#pragma once"))
    )
    with TemporaryDirectory(prefix="bot-database-tasks-") as directory:
        source = Path(directory) / "test.cpp"
        binary = source.with_suffix("")
        source.write_text(STUBS + worker + SCENARIO)
        subprocess.run(
            [
                os.environ.get("BOT_TEST_CXX", "c++"),
                "-std=c++20",
                "-pthread",
                str(source),
                "-o",
                str(binary),
            ],
            check=True,
        )
        subprocess.run([str(binary)], check=True, timeout=14)
    print("PASS: SQL queue capacity, reconnect, danger retry, latest state, clear and drain")


if __name__ == "__main__":
    main()
