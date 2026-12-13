#include "creatures/players/bot/bot_engine_impl.hpp"

#include <gtest/gtest.h>

#ifndef USE_PRECOMPILED_HEADERS
	#include <algorithm>
	#include <ctime>
	#include <fstream>
	#include <iterator>
	#include <memory>
	#include <string>
	#include <utility>
	#include <vector>
#endif

namespace {
// Inspect the production engine as in bot_hibernation_it.cpp. Never submit
// fixture data to the SQL worker, which runs on a separate connection.
template<class Tag, auto Pointer>
struct DangerAccess {
	friend auto dangerMember(Tag) {
		return Pointer;
	}
};
#define DANGER_ACCESS(Tag, Member) \
	struct Tag { friend auto dangerMember(Tag); }; \
	template struct DangerAccess<Tag, &BotEngine::Member>

DANGER_ACCESS(Update, updateDangerZone);
DANGER_ACCESS(Baseline, readDangerBaseline);
DANGER_ACCESS(Record, recordDanger);
DANGER_ACCESS(Command, dangerCommand);
DANGER_ACCESS(Roster, bots_);
DANGER_ACCESS(Health, dangerNoteHealth);
DANGER_ACCESS(Disarmed, dangerNearDisarmed_);
DANGER_ACCESS(Zones, dangerZones_);
DANGER_ACCESS(Deadline, dangerNextExpiryS_);
DANGER_ACCESS(Party, dangerWantsParty);
DANGER_ACCESS(Avoids, dangerAvoids);
#undef DANGER_ACCESS
struct DangerFlags { friend auto dangerMember(DangerFlags); };
template struct DangerAccess<DangerFlags, &ConfigManager::m_configBoolean>;

constexpr uint32_t scriptId = 1502;
constexpr int64_t ttl = 7 * 24 * 3600;

class BotDanger : public testing::Test {
protected:
	Database &db = g_database();
	const bool previous = g_configManager().getBoolean(BOT_DANGER_ZONES_ENABLE);

	void SetUp() override {
		(g_configManager().*dangerMember(DangerFlags {}))[BOT_DANGER_ZONES_ENABLE] = true;
	}

	void createZoneTable() {
		std::ifstream migration("database/bots/25_bot_hunt_danger.sql");
		ASSERT_TRUE(migration);
		std::string ddl { std::istreambuf_iterator<char>(migration), std::istreambuf_iterator<char>() };
		const auto start = ddl.find("CREATE TABLE IF NOT EXISTS");
		ASSERT_NE(start, std::string::npos);
		ddl.replace(0, start + 6, "CREATE TEMPORARY");
		ASSERT_TRUE(db.executeQuery(ddl));
	}

	void TearDown() override {
		(g_configManager().*dangerMember(DangerFlags {}))[BOT_DANGER_ZONES_ENABLE] = previous;
		static_cast<void>(g_botDatabaseTasks().takeDangerEvents());
		EXPECT_TRUE(db.executeQuery("DROP TEMPORARY TABLE IF EXISTS bot_hunt_danger"));
	}
};

TEST_F(BotDanger, UnreadBaselineDefersEventsAcrossReloadAndRecoversExistingCounters) {
	// A broken projection on this connection simulates an unavailable baseline.
	ASSERT_TRUE(db.executeQuery("CREATE TEMPORARY TABLE bot_hunt_danger (unknown_column INT)"));
	const auto read = dangerMember(Baseline {});
	const auto record = dangerMember(Record {});
	auto engine = std::make_unique<BotEngine>();
	ASSERT_TRUE(((*engine).*read)().empty());
	ASSERT_NE(g_botDatabaseTasks().dangerStats().retryLoadAt, 0);
	const BotState probe {};
	const auto before = std::time(nullptr);
	((*engine).*record)(probe, scriptId, Position(101, 101, 5), false, "test");
	const auto after = std::time(nullptr);
	EXPECT_TRUE(engine->captureReloadState().dangerZones.empty());
	EXPECT_EQ(g_botDatabaseTasks().dangerStats().pending, 0u);
	EXPECT_EQ(g_botDatabaseTasks().dangerStats().deferred, 1u);
	EXPECT_NE(((*engine).*dangerMember(Command {}))("clear").find("refused"), std::string::npos);

	auto replacement = std::make_unique<BotEngine>();
	replacement->restoreReloadState(engine->captureReloadState());
	engine.reset();
	ASSERT_TRUE(((*replacement).*read)().empty());
	EXPECT_EQ(g_botDatabaseTasks().dangerStats().deferred, 1u);

	ASSERT_TRUE(db.executeQuery("DROP TEMPORARY TABLE bot_hunt_danger"));
	ASSERT_NO_FATAL_FAILURE(createZoneTable());
	ASSERT_TRUE(db.executeQuery(
		"INSERT INTO bot_hunt_danger VALUES (1502,100,100,5,14,3,45,1,0,UNIX_TIMESTAMP()-100,UNIX_TIMESTAMP()+604700)"));

	// Test the merged snapshots directly. The worker uses a separate DB connection.
	const auto replayed = ((*replacement).*read)();
	ASSERT_EQ(replayed.size(), 1u);
	const auto& zone = replayed.front();
	EXPECT_EQ(zone.center, Position(100, 100, 5));
	EXPECT_EQ(zone.score, 65);
	EXPECT_EQ(zone.deaths, 1u);
	EXPECT_EQ(zone.nearDeaths, 1u);
	EXPECT_EQ(zone.minParty, 3u);
	EXPECT_GE(zone.lastSeenS, before);
	EXPECT_LE(zone.lastSeenS, after);
	EXPECT_EQ(zone.expiresAtS - zone.lastSeenS, ttl);
	EXPECT_EQ(g_botDatabaseTasks().dangerStats().deferred, 0u);
	EXPECT_EQ(g_botDatabaseTasks().dangerStats().retryLoadAt, 0);
}

TEST_F(BotDanger, InvalidCommandsCannotClearAllOrWrapCoordinatesBeforePersistence) {
	// Keep the independent SQL worker out of the test, even on a parser regression.
	auto& tasks = g_botDatabaseTasks();
	tasks.retryDangerLoadAt(std::time(nullptr) + 5);
	auto engine = std::make_unique<BotEngine>();
	const auto command = dangerMember(Command {});
	for (const auto* input : {
		"clear abc", "clear 0", "clear -1", "clear +1", "clear 77x", "clear 77 78", "clear 4294967296",
		"add 0 100 100 7", "add -1 100 100 7", "add 77 65636 100 263 death", "add 77 65536 100 7",
		"add 77 100 65536 7", "add 77 100 100 16", "add 77 100 100 -1", "add 77 100 100 7x",
		"add 77 100 100", "add 77 100 100 7 typo", "add 77 100 100 7 death X extra",
		"check 77x", "list extra"
	}) {
		EXPECT_EQ(((*engine).*command)(input).find("Usage:"), 0u) << input;
	}
	EXPECT_EQ(tasks.dangerStats().pending, 0u);
	EXPECT_EQ(tasks.dangerStats().deferred, 0u);
	EXPECT_NE(((*engine).*command)("clear").find("refused"), std::string::npos);
	EXPECT_NE(((*engine).*command)("clear 77").find("refused"), std::string::npos);
	((*engine).*command)("add 60001 1234 5678 7 near");
	((*engine).*dangerMember(Roster {})).emplace_back().name = "Pilot Knight";
	EXPECT_NE(((*engine).*command)("add 60003 500 501 7 death Pilot Knight").find("waiting"), std::string::npos);
	((*engine).*command)("add 60002 65535 65535 0");
	const auto accepted = tasks.takeDangerEvents();
	ASSERT_EQ(accepted.size(), 3u);
	EXPECT_FALSE(accepted.front().death);
	EXPECT_TRUE(accepted.back().death);
	EXPECT_EQ(accepted.back().key.x, 65535u);
	EXPECT_EQ(accepted.back().key.z, 0u);
}

TEST_F(BotDanger, DeferredEventsExtendOnlyZonesThatWereActiveAtEventTime) {
	ASSERT_NO_FATAL_FAILURE(createZoneTable());
	const int64_t now = std::time(nullptr);
	// All four rows are expired at read time. On floor 5 the death preceded
	// expiry by a second. On floor 3 the event landed exactly on the deadline.
	for (const auto& [floor, expiry] : std::vector<std::pair<int, int64_t>> {
		{ 5, now - 5 }, { 3, now - 6 }, { 7, now - ttl - 9 }, { 9, now - 4 }
	}) {
		ASSERT_TRUE(db.executeQuery(fmt::format(
			"INSERT INTO bot_hunt_danger VALUES (1502,100,100,{},14,3,45,1,0,{},{})",
			floor, expiry - ttl, expiry)));
	}

	auto& tasks = g_botDatabaseTasks();
	tasks.retryDangerLoadAt(now);
	ASSERT_TRUE(tasks.deferDanger({ { scriptId, 101, 101, 5 }, 1, now - 6, true }));
	ASSERT_TRUE(tasks.deferDanger({ { scriptId, 101, 101, 3 }, 1, now - 6, false }));
	// A chain of events on floor 7 bridges a full TTL. Floor 8 expires
	// without renewal. Arrival order must not replace event order.
	ASSERT_TRUE(tasks.deferDanger({ { scriptId, 101, 101, 7 }, 1, now - 11, false }));
	ASSERT_TRUE(tasks.deferDanger({ { scriptId, 101, 101, 8 }, 1, now - ttl - 1, true }));
	ASSERT_TRUE(tasks.deferDanger({ { scriptId, 101, 101, 7 }, 1, now - ttl - 10, true }));
	auto engine = std::make_unique<BotEngine>();
	const auto replayed = ((*engine).*dangerMember(Baseline {}))();
	ASSERT_EQ(replayed.size(), 3u);
	ASSERT_EQ(engine->captureReloadState().dangerZones.size(), 3u);
	const auto& renewed = replayed[1];
	EXPECT_EQ(renewed.center, Position(100, 100, 5));
	EXPECT_EQ(renewed.deaths, 2u);
	EXPECT_EQ(renewed.score, 90);
	EXPECT_EQ(renewed.expiresAtS, now - 6 + ttl);
	const auto& fresh = replayed[2];
	EXPECT_EQ(fresh.center, Position(101, 101, 3));
	EXPECT_EQ(fresh.deaths, 0u);
	EXPECT_EQ(fresh.nearDeaths, 1u);
	EXPECT_EQ(fresh.score, 20);
	const auto& chain = replayed[0];
	EXPECT_EQ(chain.center, Position(100, 100, 7));
	EXPECT_EQ(chain.deaths, 2u);
	EXPECT_EQ(chain.nearDeaths, 1u);
	EXPECT_EQ(chain.score, 100);
	EXPECT_EQ(chain.expiresAtS, now - 11 + ttl);
}

TEST_F(BotDanger, PreparedStartupLoadsOnlyUnexpiredRowsFromMigration25) {
	std::ifstream migration("database/bots/25_bot_hunt_danger.sql");
	ASSERT_TRUE(migration);
	std::string ddl { std::istreambuf_iterator<char>(migration), std::istreambuf_iterator<char>() };
	const auto start = ddl.find("CREATE TABLE IF NOT EXISTS");
	ASSERT_NE(start, std::string::npos);
	ddl.replace(0, start + 6, "CREATE TEMPORARY");
	ASSERT_TRUE(db.executeQuery(ddl));
	ASSERT_TRUE(db.executeQuery(
		"INSERT INTO bot_hunt_danger VALUES "
		"(1502,100,100,5,14,3,45,1,0,UNIX_TIMESTAMP(),UNIX_TIMESTAMP()+604800),"
		"(1502,100,100,3,14,3,45,1,0,UNIX_TIMESTAMP(),UNIX_TIMESTAMP()+604800),"
		"(1502,100,100,7,14,3,90,2,0,UNIX_TIMESTAMP()-604800,UNIX_TIMESTAMP())"));
	ASSERT_TRUE(db.executeQuery(ddl));

	auto engine = std::make_unique<BotEngine>();
	std::string error;
	ASSERT_TRUE(engine->prepareAuthoredData(error)) << error;
	engine->loadHuntData();
	const auto loaded = engine->captureReloadState();
	ASSERT_EQ(loaded.dangerZones.size(), 2u);
	for (const auto &zone : loaded.dangerZones) {
		EXPECT_EQ(zone.scriptId, scriptId);
		EXPECT_NE(zone.center.z, 7u);
		EXPECT_EQ(zone.score, 45);
		EXPECT_EQ(zone.minParty, 3u);
		EXPECT_EQ(zone.expiresAtS - zone.lastSeenS, ttl);
	}
	EXPECT_TRUE(((*engine).*dangerMember(Party {}))(scriptId));
	EXPECT_TRUE(loaded.dangerCleanupPending);
	BotState probe;
	probe.partyHuntId = 57002;
	ASSERT_FALSE(s_partyHuntMembers.contains(probe.partyHuntId));
	auto &members = s_partyHuntMembers[probe.partyHuntId];
	members = { 65001, 65002 };
	const Position center(100, 100, 5);
	EXPECT_TRUE(((*engine).*dangerMember(Avoids {}))(probe, scriptId, center));
	members.push_back(65003);
	EXPECT_FALSE(((*engine).*dangerMember(Avoids {}))(probe, scriptId, center));
	s_partyHuntMembers.erase(probe.partyHuntId);
	probe.partyHuntId = 0;
	auto &enabled = (g_configManager().*dangerMember(DangerFlags {}))[BOT_DANGER_ZONES_ENABLE];
	enabled = false;
	EXPECT_FALSE(((*engine).*dangerMember(Avoids {}))(probe, scriptId, center));
	EXPECT_FALSE(((*engine).*dangerMember(Party {}))(scriptId));
	enabled = true;

	auto replacement = std::make_unique<BotEngine>();
	ASSERT_TRUE(replacement->prepareAuthoredData(error)) << error;
	replacement->loadHuntData(true);
	EXPECT_TRUE(replacement->captureReloadState().dangerZones.empty());
	EXPECT_FALSE(replacement->captureReloadState().dangerCleanupPending);
	// A near death occurs after candidate preparation, before the reload commits.
	((*engine).*dangerMember(Update {}))(scriptId, Position(101, 101, 5), false, 1, std::time(nullptr));
	((*engine).*dangerMember(Disarmed {})).insert(65001);
	replacement->restoreReloadState(engine->captureReloadState());
	const auto restored = replacement->captureReloadState();
	ASSERT_EQ(restored.dangerZones.size(), 2u);
	EXPECT_TRUE(restored.dangerCleanupPending);
	const auto matched = std::ranges::find_if(restored.dangerZones, [](const auto &zone) { return zone.center.z == 5; });
	ASSERT_NE(matched, restored.dangerZones.end());
	EXPECT_EQ(matched->center, Position(100, 100, 5));
	EXPECT_EQ(matched->score, 65);
	EXPECT_EQ(matched->nearDeaths, 1u);
	EXPECT_EQ(matched->deaths, 1u);
	ASSERT_TRUE(restored.dangerNearDisarmed.contains(65001));
	BotState bot;
	bot.guid = 65001;
	const auto player = std::make_shared<Player>(nullptr);
	ASSERT_GE(player->getHealth() * 2, player->getMaxHealth());
	((*replacement).*dangerMember(Health {}))(bot, player);
	EXPECT_FALSE(replacement->captureReloadState().dangerNearDisarmed.contains(65001));
}

TEST_F(BotDanger, ExpiryAllowsSoloHuntsWithoutListingZonesAndDoesNotReviveOldCounts) {
	auto engine = std::make_unique<BotEngine>();
	const auto now = std::time(nullptr);
	const auto update = dangerMember(Update {});
	const auto party = dangerMember(Party {});
	const Position center(100, 100, 7);
	((*engine).*update)(scriptId, center, true, 2, now);
	((*engine).*update)(scriptId, center, true, 2, now);
	ASSERT_TRUE(((*engine).*party)(scriptId));
	auto &zones = (*engine).*dangerMember(Zones {});
	ASSERT_EQ(zones.size(), 1u);
	zones.front().expiresAtS = now;
	(*engine).*dangerMember(Deadline {}) = now;
	auto replacement = std::make_unique<BotEngine>();
	replacement->restoreReloadState(engine->captureReloadState());
	EXPECT_TRUE(replacement->captureReloadState().dangerZones.empty());
	EXPECT_FALSE(((*replacement).*party)(scriptId));
	EXPECT_FALSE(((*engine).*party)(scriptId));
	EXPECT_TRUE(zones.empty());

	// A record can arrive before the next tick or party lookup.
	((*engine).*update)(scriptId, center, true, 2, now);
	ASSERT_EQ(zones.size(), 1u);
	zones.front().expiresAtS = now;
	const Position nearby(101, 101, 7);
	const auto fresh = ((*engine).*update)(scriptId, nearby, false, 1, now);
	EXPECT_EQ(zones.size(), 1u);
	EXPECT_EQ(fresh.center, nearby);
	EXPECT_EQ(fresh.deaths, 0u);
	EXPECT_EQ(fresh.nearDeaths, 1u);
	EXPECT_EQ(fresh.minParty, 2u);
	EXPECT_EQ(fresh.radius, 12);
	EXPECT_EQ(fresh.score, 20);
	EXPECT_EQ(fresh.expiresAtS, now + ttl);
}
}
