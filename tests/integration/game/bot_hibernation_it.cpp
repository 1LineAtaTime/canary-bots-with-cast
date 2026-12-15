#include "account/account.hpp"
#include "creatures/players/bot/bot_engine_impl.hpp"
#include "creatures/players/bot/bot_engine_loader.hpp"
#include "creatures/players/cast/cast_publisher.hpp"
#include "creatures/players/grouping/groups.hpp"
#include "creatures/players/livestream/livestream.hpp"
#include "creatures/players/vocations/vocation.hpp"
#include "game/camera_catalog.hpp"
#include "items/containers/container.hpp"
#include "lua/functions/core/game/game_functions.hpp"
#include "map/town.hpp"
#include "map/utils/mapsector.hpp"
#include "server/network/connection/connection.hpp"

#include <gtest/gtest.h>

#ifndef USE_PRECOMPILED_HEADERS
	#include <cstdlib>
	#include <ctime>
	#include <functional>
	#include <memory>
	#include <string>
	#include <unordered_map>
	#include <utility>
	#include <vector>
#endif

namespace {
// Exercise the production engine. Like lifecycle_bridge.cpp, obtain pointers to
// private members in the test TU only, without changing the plugin ABI.
template<class Tag, auto Pointer>
struct HibernationAccess {
	friend auto accessMember(Tag) {
		return Pointer;
	}
};
#define HIBERNATION_ACCESS(Tag, Field) \
	struct Tag { friend auto accessMember(Tag); }; \
	template struct HibernationAccess<Tag, &Field>

HIBERNATION_ACCESS(SleptAt, BotEngine::s_hibernatedAtMs);
HIBERNATION_ACCESS(Death, BotEngine::dyingBots_);
HIBERNATION_ACCESS(IceFishing, BotEngine::iceFishing_);
HIBERNATION_ACCESS(Rescues, BotEngine::pendingRescues_);
HIBERNATION_ACCESS(Roaming, BotEngine::s_roam);
HIBERNATION_ACCESS(Reserve, BotEngine::s_roamLedger);
HIBERNATION_ACCESS(Beds, BotEngine::bedSleepers_);
HIBERNATION_ACCESS(RealismTick, BotEngine::tickRealismTimers);
HIBERNATION_ACCESS(EndRoam, BotEngine::endRoamSession);
HIBERNATION_ACCESS(ExitParty, BotEngine::exitPartyMode);
HIBERNATION_ACCESS(PartyHuntTick, BotEngine::doPartyHunt);
HIBERNATION_ACCESS(HuntScripts, BotEngine::huntScripts_);
HIBERNATION_ACCESS(TravelPositions, BotEngine::travelPositions_);
HIBERNATION_ACCESS(AdvanceTravel, BotEngine::virtualAdvanceTraveling);
HIBERNATION_ACCESS(DissolveVirtual, BotEngine::dissolveVirtualPartyHunt);
HIBERNATION_ACCESS(Dissolve, BotEngine::dissolvePartyHunt);
HIBERNATION_ACCESS(Experience, Player::experience);
HIBERNATION_ACCESS(FixtureAccount, Player::account);
HIBERNATION_ACCESS(Viewers, Player::setSyntheticCastViewers);
HIBERNATION_ACCESS(LoadedEngine, BotEngineLoader::engine_);
HIBERNATION_ACCESS(CachedBooleans, ConfigManager::m_configBoolean);
HIBERNATION_ACCESS(CachedNumbers, ConfigManager::m_configInteger);
HIBERNATION_ACCESS(PublishExecutor, CastPublisher::executor);
HIBERNATION_ACCESS(SessionClient, Player::client);
HIBERNATION_ACCESS(SessionPlayer, ProtocolGame::player);
HIBERNATION_ACCESS(ReplaceSession, ProtocolGame::replacePlayerClient);
HIBERNATION_ACCESS(ReleaseSession, Protocol::release);
HIBERNATION_ACCESS(LivestreamSessions, LivestreamManager::sessions);
HIBERNATION_ACCESS(FixtureIp, Connection::ip);
#undef HIBERNATION_ACCESS

void setViewers(const std::shared_ptr<Player> &player, uint32_t count) {
	((*player).*accessMember(Viewers {}))(count);
}

class BotHibernation : public testing::Test {
protected:
	static constexpr uint32_t leader = 74001, support = 74002, third = 74003;
	static constexpr uint32_t hunt = 712, assembly = 831;
	const uint32_t originalPending = s_audFirstActPending;
	std::unique_ptr<BotEngine> engine = std::make_unique<BotEngine>();
	std::vector<std::shared_ptr<Player>> players;

	template<class Tag>
	auto &state(Tag tag) {
		return (*engine).*accessMember(tag);
	}

	BotState &bot(uint32_t id) {
		return *engine->getBotState(id);
	}

	void SetUp() override {
		// A reload snapshot without Player references bypasses registration,
		// channel membership and the SQL roster. Attach the actual players below.
		BotReloadSnapshot snapshot;
		snapshot.schedulerEnabled = false;
		for (uint32_t id : {leader, support, third}) {
			auto &entry = snapshot.entries.emplace_back();
			entry.guid = id;
			entry.name = "Fixture" + std::to_string(id);
			entry.active = true;
			entry.state = BotAIState::IDLE;
			entry.position = Position(2200 + id - leader, 2200, 7);
		}
		engine->restoreReloadState(snapshot);
		for (const auto &entry : snapshot.entries) {
			auto player = std::make_shared<Player>(nullptr);
			player->setGroup(std::make_shared<Group>());
			player->setTown(std::make_shared<Town>(1));
			player->setGUID(entry.guid);
			player->setName(entry.name);
			player->setID();
			player->setBotPlayer(true);
			player->setOnline(true);
			// No asynchronous saves for synthetic identities in a memory round trip.
			player->discardPersistence();
			(*player).*accessMember(Experience {}) = 4200;
			const auto backpack = Container::create(ITEM_BACKPACK, 10);
			ASSERT_TRUE(backpack);
			std::static_pointer_cast<Cylinder>(player)->internalAddThing(CONST_SLOT_BACKPACK, backpack);
			backpack->addThing(Item::CreateItem(ITEM_GOLD_COIN, 17));
			ASSERT_EQ(player->getMoney(), 17);
			bot(entry.guid).playerRef = player;
			players.push_back(player);
		}
	}

	void TearDown() override {
		for (const auto &player : players) {
			setViewers(player, 0);
			if (const auto party = player->getParty()) {
				party->disband();
			}
			if (player->getTile() && !player->isRemoved()) {
				g_game().removeCreature(player, false);
			}
			const auto id = player->getGUID();
			s_audBot.erase(id);
			s_lootRun.erase(id);
			s_lure.erase(id);
			s_kite.erase(id);
			s_partyLeaderId.erase(id);
			s_partyWasInactive.erase(id);
			s_botToPartyHunt.erase(id);
			s_rvMember.erase(id);
			s_reclaimToInactive.erase(id);
			s_travelStartTime.erase(id);
			s_travelDestPOI.erase(id);
			s_travelSrcPOI.erase(id);
			s_travelArriveTarget.erase(id);
			s_pendingInvites.erase(id);
		}
		s_audFirstActPending = originalPending;
		s_partyAssembly.erase(assembly);
		s_partyHuntMembers.erase(hunt);
		s_partyHuntScript.erase(hunt);
		s_partyHuntLeaderGuid.erase(hunt);
	}

	void seedActivity(uint32_t id) {
		auto &b = bot(id);
		b.hasWalkTarget = true;
		b.pendingNavDest = "depot";
		b.huntWaypointIdx = 13;
		s_audBot[id].wakeAtMs = 123;
		++s_audFirstActPending;
		s_lootRun.try_emplace(id);
		s_lure.try_emplace(id);
		s_kite.try_emplace(id);
		state(SleptAt {})[id] = 17;
		state(Rescues {})[id].dest = Position(2204, 2201, 7);
		state(IceFishing {}).try_emplace(id);
		state(Roaming {}).try_emplace(id);
		state(Reserve {}).try_emplace(id);
	}

	void expectActivity(uint32_t id) {
		const auto &b = bot(id);
		EXPECT_EQ(b.getPlayer(), players.at(id - leader));
		EXPECT_TRUE(b.active);
		EXPECT_FALSE(b.hibernated);
		EXPECT_TRUE(b.hasWalkTarget);
		EXPECT_EQ(b.pendingNavDest, "depot");
		EXPECT_EQ(b.huntWaypointIdx, 13);
		EXPECT_EQ(b.currentPos, Position(2200 + id - leader, 2200, 7));
		EXPECT_EQ(s_audBot.at(id).wakeAtMs, 123);
		EXPECT_TRUE(s_lootRun.contains(id));
		EXPECT_TRUE(s_lure.contains(id));
		EXPECT_TRUE(s_kite.contains(id));
		EXPECT_EQ(state(SleptAt {}).at(id), 17);
		EXPECT_TRUE(state(Rescues {}).contains(id));
		EXPECT_TRUE(state(IceFishing {}).contains(id));
		EXPECT_TRUE(state(Roaming {}).contains(id));
		EXPECT_TRUE(state(Reserve {}).contains(id));
		EXPECT_FALSE(engine->getHibernatedBotPlayer(id));
	}

	void formGroup(bool assembling) {
		s_partyHuntLeaderGuid[hunt] = leader;
		s_partyHuntMembers[hunt] = {leader, support, third};
		for (uint32_t id : {leader, support, third}) {
			auto &b = bot(id);
			b.partyHuntId = hunt;
			b.partyLeaderGuid = leader;
			b.isPartyHuntLeader = id == leader;
			b.state = id == leader ? BotAIState::HUNTING : BotAIState::PARTY;
			s_botToPartyHunt[id] = hunt;
		}
		if (assembling) {
			auto &a = s_partyAssembly[assembly];
			a.assemblyId = assembly;
			a.kind = RvKind::BOT_LED_HUNT;
			a.partyHuntId = hunt;
			a.leaderGuid = leader;
			for (uint32_t id : {support, third}) {
				a.members.emplace_back().guid = id;
				s_rvMember[id] = assembly;
			}
		}
	}

	void placeInWorld() {
		const auto install = [](const Position &p) {
			if (g_game().map.getTile(p)) return;
			const auto tile = std::make_shared<DynamicTile>(p);
			tile->setGround(Item::CreateItem(106));
			g_game().map.getBestMapSector(p.x, p.y)->createFloor(p.z)->setTile(p.x, p.y, tile);
		};
		install(Position(31970, 32283, 7)); // Production wakeBot staging tile.
		for (uint16_t x = 2196; x <= 2206; ++x) {
			for (uint16_t y = 2196; y <= 2204; ++y) install(Position(x, y, 7));
		}
		for (const auto &player : players) {
			ASSERT_TRUE(g_game().internalPlaceCreature(player, bot(player->getGUID()).currentPos, false, true));
		}
	}
};

TEST_F(BotHibernation, AllVetoesPreserveActivityTwice) {
	seedActivity(support);
	const auto player = players.at(1);
	const auto refuse = [&] {
		const auto task = bot(support).state;
		const auto pos = player->getPosition();
		const auto group = bot(support).partyHuntId;
		for (int attempt = 0; attempt < 2; ++attempt) {
			ASSERT_FALSE(engine->hibernateBot(support));
			expectActivity(support);
			EXPECT_EQ(s_audFirstActPending, originalPending + 1);
			EXPECT_EQ(bot(support).state, task);
			EXPECT_EQ(bot(support).partyHuntId, group);
			EXPECT_EQ(player->getPosition(), pos);
			EXPECT_EQ(player->getExperience(), 4200);
			EXPECT_EQ(player->getMoney(), 17);
			EXPECT_TRUE(player->isOnline());
		}
	};

	setViewers(player, 1);
	ASSERT_NO_FATAL_FAILURE(refuse());
	setViewers(player, 0);
	state(Death {})[support] = player;
	ASSERT_NO_FATAL_FAILURE(refuse());
	state(Death {}).erase(support);
	s_rvMember[support] = assembly;
	ASSERT_NO_FATAL_FAILURE(refuse());
	s_rvMember.erase(support);
	s_partyLeaderId[support] = 33;
	ASSERT_NO_FATAL_FAILURE(refuse());
	s_partyLeaderId.erase(support);
	formGroup(false);
	ASSERT_NO_FATAL_FAILURE(refuse());
}

TEST_F(BotHibernation, ProtectedMemberKeepsEntireAssemblyIntact) {
	formGroup(true);
	for (auto id : {leader, support, third}) seedActivity(id);
	s_pendingInvites[third].inviterCreatureId = 51;
	setViewers(players.at(2), 1);
	for (int attempt = 0; attempt < 2; ++attempt) {
		ASSERT_FALSE(engine->hibernateBot(leader));
		for (auto id : {leader, support, third}) expectActivity(id);
		EXPECT_EQ(s_rvMember.at(support), assembly);
		EXPECT_EQ(s_rvMember.at(third), assembly);
		EXPECT_EQ(s_partyAssembly.at(assembly).members.size(), 2);
		EXPECT_EQ(s_pendingInvites.at(third).inviterCreatureId, 51);
	}
}

TEST_F(BotHibernation, AutonomousBrainGuardsSoloAndGroupHibernation) {
	// Construct the runtime without loading a developer's socket or credentials.
	const auto *configured = std::getenv("CANARY_BRAIN_CONFIG");
	const std::string previous = configured ? configured : "";
	const bool hadConfig = configured != nullptr;
	ASSERT_EQ(setenv("CANARY_BRAIN_CONFIG", "/dev/null/disabled", 1), 0);
	engine->brain_ = std::make_unique<botbrain::Runtime>();
	ASSERT_EQ(hadConfig ? setenv("CANARY_BRAIN_CONFIG", previous.c_str(), 1) : unsetenv("CANARY_BRAIN_CONFIG"), 0);
	auto &runtime = *engine->brain_;
	runtime.mode = "active";
	runtime.autonomous = support;
	runtime.autonomousNativeFallback = true;
	seedActivity(support);
	for (int attempt = 0; attempt < 2; ++attempt) {
		ASSERT_FALSE(engine->hibernateBot(support));
		expectActivity(support);
	}
	runtime.autonomousNativeFallback = false;
	runtime.keepAwake = true;
	runtime.heartbeat = botMonoMs();
	ASSERT_FALSE(engine->hibernateBot(support));
	runtime.keepAwake = false;
	runtime.roster.push_back(support);
	runtime.sessions.try_emplace(support);
	ASSERT_TRUE(engine->brainOwns(support));
	ASSERT_FALSE(engine->hibernateBot(support));
	formGroup(false);
	ASSERT_FALSE(engine->hibernateBot(leader));
	EXPECT_FALSE(bot(leader).hibernated);
	expectActivity(support);
}

TEST_F(BotHibernation, RefusedBedAndRoamStillRunCallerCleanup) {
	auto &b = bot(support);
	auto p = b.getPlayer();
	setViewers(p, 1);
	auto &bed = state(Beds {})[support];
	bed.bedPos = p->getPosition();
	bed.untilMs = OTSYS_TIME() + 60000;
	((*engine).*accessMember(RealismTick {}))();
	EXPECT_FALSE(state(Beds {}).contains(support));
	EXPECT_FALSE(b.hibernated);
	using EndReason = decltype(state(Roaming {})[support].retireWhy);
	state(Roaming {}).try_emplace(support);
	state(Reserve {}).try_emplace(support);
	b.hasWalkTarget = true;
	((*engine).*accessMember(EndRoam {}))(b, EndReason::SESSION_TTL);
	EXPECT_FALSE(b.hibernated);
	EXPECT_FALSE(b.hasWalkTarget);
	EXPECT_FALSE(state(Roaming {}).contains(support));
	EXPECT_TRUE(state(Reserve {}).contains(support));
	EXPECT_EQ(b.getPlayer(), p);
}

TEST_F(BotHibernation, HumanAssemblyBlocksReclaimUntilEachMemberLeaves) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	auto &a = s_partyAssembly[assembly];
	a.assemblyId = assembly;
	a.kind = RvKind::HUMAN_LED;
	a.leaderCreatureId = 9007;
	for (auto id : {support, third}) {
		a.members.emplace_back().guid = id;
		s_rvMember[id] = assembly;
		s_partyLeaderId[id] = a.leaderCreatureId;
		s_partyWasInactive[id] = true;
	}
	ASSERT_FALSE(engine->deactivateBot(support));
	ASSERT_FALSE(engine->hibernateBot(support));
	ASSERT_TRUE(bot(support).active);
	((*engine).*accessMember(ExitParty {}))(bot(support));
	EXPECT_FALSE(s_partyLeaderId.contains(support));
	EXPECT_FALSE(s_rvMember.contains(support));
	EXPECT_EQ(s_rvMember.at(third), assembly);
	ASSERT_EQ(s_partyAssembly.at(assembly).members.size(), 1);
	EXPECT_EQ(s_partyAssembly.at(assembly).members.front().guid, third);
	((*engine).*accessMember(ExitParty {}))(bot(third));
	EXPECT_FALSE(s_partyAssembly.contains(assembly));
	EXPECT_FALSE(s_rvMember.contains(third));
	for (auto id : {support, third}) {
		ASSERT_TRUE(engine->hibernateBot(id));
		EXPECT_FALSE(bot(id).active);
		EXPECT_FALSE(bot(id).hibernated);
	}
}

TEST_F(BotHibernation, RefusedDeactivationFallsBackToHibernation) {
	class RejectDeactivation final : public BotEngine {
	public:
		bool deactivateBot(uint32_t) override {
			++attempts;
			return false;
		}
		unsigned attempts = 0;
	};
	auto rejecting = std::make_unique<RejectDeactivation>();
	BotReloadSnapshot snapshot;
	auto &entry = snapshot.entries.emplace_back();
	entry.guid = support;
	entry.active = true;
	entry.state = BotAIState::TRAVELING;
	rejecting->restoreReloadState(snapshot);
	s_reclaimToInactive.insert(support);
	EXPECT_TRUE(rejecting->hibernateBot(support));
	EXPECT_EQ(rejecting->attempts, 1u);
	EXPECT_TRUE(rejecting->getBotState(support)->hibernated);
	EXPECT_TRUE(s_reclaimToInactive.contains(support));
}

TEST_F(BotHibernation, AssembledGroupRejectsIndependentReclaimAndForeignAssembly) {
	formGroup(false);
	bot(support).state = BotAIState::IDLE;
	ASSERT_FALSE(engine->deactivateBot(support));
	ASSERT_FALSE(engine->hibernateBot(support));
	state(Death {})[third] = players.back();
	ASSERT_FALSE(engine->hibernateBot(leader));
	state(Death {}).erase(third);
	s_rvMember[third] = assembly;
	s_partyAssembly[assembly].kind = RvKind::HUMAN_LED;
	ASSERT_FALSE(engine->hibernateBot(leader));
	EXPECT_TRUE(s_partyAssembly.contains(assembly));
	s_partyAssembly.erase(assembly);
	s_rvMember.erase(third);
	for (auto id : {leader, support, third}) {
		EXPECT_FALSE(bot(id).hibernated);
		EXPECT_TRUE(bot(id).active);
		bot(id).playerRef.reset();
	}
	ASSERT_TRUE(engine->hibernateBot(leader));
	for (auto id : {leader, support, third}) EXPECT_TRUE(bot(id).hibernated);
}

TEST_F(BotHibernation, UnknownAndAlreadyAsleepReturnFalseAndDoNotRepeatCleanup) {
	EXPECT_FALSE(engine->hibernateBot(990099));
	bot(leader).playerRef.reset();
	seedActivity(leader);
	ASSERT_TRUE(engine->hibernateBot(leader));
	EXPECT_TRUE(bot(leader).hibernated);
	EXPECT_FALSE(state(Rescues {}).contains(leader));
	EXPECT_FALSE(state(IceFishing {}).contains(leader));
	EXPECT_FALSE(state(Roaming {}).contains(leader));
	EXPECT_FALSE(state(Reserve {}).contains(leader));
	EXPECT_FALSE(s_lootRun.contains(leader));
	EXPECT_FALSE(s_lure.contains(leader));
	EXPECT_FALSE(s_kite.contains(leader));
	EXPECT_EQ(s_audFirstActPending, originalPending);
	state(SleptAt {})[leader] = 18;
	EXPECT_FALSE(engine->hibernateBot(leader));
	EXPECT_EQ(state(SleptAt {}).at(leader), 18);
}

TEST_F(BotHibernation, CommandAndSoloWakeKeepTheSamePlayerAndInventory) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	const auto &p = players.front();
	ASSERT_EQ(engine->executeCommand(bot(leader).name, "hibernate"), "Bot 'Fixture74001' hibernated.");
	ASSERT_EQ(engine->getHibernatedBotPlayer(leader), p);
	ASSERT_EQ(engine->getHibernatedBotGuidByName(bot(leader).name), leader);
	ASSERT_TRUE(engine->wakeBot(leader));
	EXPECT_EQ(bot(leader).getPlayer(), p);
	EXPECT_EQ(p->getExperience(), 4200);
	EXPECT_EQ(p->getMoney(), 17);
	EXPECT_TRUE(p->isOnline());
	EXPECT_FALSE(bot(leader).hibernated);
}

TEST_F(BotHibernation, PendingRescueLandsAtItsDestinationBeforeEnteringThePool) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	const auto &p = players.front();
	const auto before = p->getPosition();
	const Position destination(2204, 2201, 7);
	ASSERT_NE(before, destination);
	auto &pending = state(Rescues {});
	pending[leader].dest = destination;
	pending[leader].site = "hibernation_fixture";
	setViewers(p, 1);
	ASSERT_FALSE(engine->hibernateBot(leader));
	EXPECT_EQ(p->getPosition(), before);
	ASSERT_EQ(pending.at(leader).dest, destination);
	setViewers(p, 0);
	ASSERT_TRUE(engine->hibernateBot(leader));
	EXPECT_FALSE(pending.contains(leader));
	ASSERT_EQ(engine->getHibernatedBotPlayer(leader), p);
	EXPECT_EQ(p->getLoginPosition(), destination);
	EXPECT_EQ(bot(leader).currentPos, destination);
	EXPECT_FALSE(engine->hibernateBot(leader));
	EXPECT_EQ(p->getLoginPosition(), destination);
}

TEST_F(BotHibernation, LuaBindingReportsRefusalSuccessAndRepeat) {
	const std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
	ASSERT_TRUE(lua);
	luaL_openlibs(lua.get());
	GameFunctions::init(lua.get());
	auto &slot = BotEngineLoader::getInstance().*accessMember(LoadedEngine {});
	ASSERT_EQ(slot, nullptr);
	ASSERT_EQ(luaL_dostring(lua.get(), "assert(Game.botHibernate(74002) == false)"), 0) << lua_tostring(lua.get(), -1);
	struct Reset {
		IBotEngine *&slot;
		~Reset() {
			slot = nullptr;
		}
	} reset {slot};
	slot = engine.get();
	setViewers(players.at(1), 1);
	ASSERT_EQ(luaL_dostring(lua.get(), "assert(Game.botHibernate(74002) == false)"), 0) << lua_tostring(lua.get(), -1);
	ASSERT_FALSE(bot(support).hibernated);
	setViewers(players.at(1), 0);
	bot(support).playerRef.reset();
	ASSERT_EQ(luaL_dostring(lua.get(), "assert(Game.botHibernate(74002) == true); assert(Game.botHibernate(74002) == false)"), 0)
		<< lua_tostring(lua.get(), -1);
	EXPECT_TRUE(bot(support).hibernated);
}

TEST_F(BotHibernation, MidAssemblyResumesHuntBeforeFirstSupportTick) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	formGroup(true);
	// The leader holds while the first support has arrived and another is still walking.
	auto &chief = bot(leader);
	chief.state = BotAIState::IDLE;
	auto &script = state(HuntScripts {}).emplace_back();
	script.id = 74010;
	script.townId = chief.townId = 1;
	chief.huntScriptId = s_partyHuntScript[hunt] = script.id;
	auto &members = s_partyAssembly.at(assembly).members;
	members.at(0).phase = RvPhase::ARRIVED;
	members.at(0).canaryJoined = true;
	members.at(1).phase = RvPhase::WALKING_IN;
	bot(third).state = BotAIState::IDLE;
	for (auto id : {support, third}) s_partyLeaderId[id] = players.front()->getID();
	const auto forming = Party::create(players.front());
	ASSERT_TRUE(forming);
	ASSERT_TRUE(forming->invitePlayer(players.at(1)));
	ASSERT_TRUE(forming->joinParty(players.at(1)));

	ASSERT_TRUE(engine->hibernateBot(leader));
	EXPECT_FALSE(s_partyAssembly.contains(assembly));
	for (auto id : {leader, support, third}) ASSERT_TRUE(bot(id).hibernated);
	ASSERT_TRUE(engine->wakeBot(third));
	const auto group = players.front()->getParty();
	ASSERT_TRUE(group);
	EXPECT_EQ(chief.state, BotAIState::HUNTING);
	EXPECT_EQ(chief.huntPhase, HuntPhase::PREPARING);
	EXPECT_FALSE(chief.pendingHuntAfterTravel);
	EXPECT_EQ(chief.huntScriptId, script.id);
	for (auto id : {support, third}) {
		EXPECT_FALSE(s_rvMember.contains(id));
		EXPECT_EQ(bot(id).state, BotAIState::PARTY);
		EXPECT_EQ(players.at(id - leader)->getParty(), group);
	}

	// Checking the materialized Party alone misses dissolution on the next tick.
	((*engine).*accessMember(PartyHuntTick {}))(bot(support));
	ASSERT_TRUE(s_partyHuntMembers.contains(hunt));
	EXPECT_EQ(s_partyHuntMembers.at(hunt).size(), 3);
	for (auto id : {leader, support, third}) {
		EXPECT_EQ(bot(id).partyHuntId, hunt);
		EXPECT_EQ(players.at(id - leader)->getParty(), group);
	}
	((*engine).*accessMember(Dissolve {}))(hunt, "fixture");
}

TEST_F(BotHibernation, MidAssemblyStartsTravelToReservedHuntInAnotherTown) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	formGroup(true);
	auto &chief = bot(leader);
	chief.state = BotAIState::IDLE;
	chief.townId = 1;
	auto &script = state(HuntScripts {}).emplace_back();
	script.id = 74011;
	script.townId = 2;
	chief.huntScriptId = s_partyHuntScript[hunt] = script.id;
	state(TravelPositions {})[1].emplace_back(Position(2200, 2202, 7), "boat");
	state(TravelPositions {})[2].emplace_back(Position(2202, 2202, 7), "boat");
	auto &traveler = bot(third);
	traveler.state = BotAIState::TRAVELING;
	traveler.travelDestTownId = 1;
	traveler.travelPhase = "walk_to_boat";
	s_partyAssembly.at(assembly).members.at(1).phase = RvPhase::TRAVELLING;

	ASSERT_TRUE(engine->hibernateBot(leader));
	ASSERT_TRUE(engine->wakeBot(leader));
	EXPECT_EQ(chief.state, BotAIState::TRAVELING);
	EXPECT_TRUE(chief.pendingHuntAfterTravel);
	EXPECT_EQ(chief.travelDestTownId, script.townId);
	EXPECT_EQ(chief.huntScriptId, script.id);
	EXPECT_EQ(traveler.state, BotAIState::PARTY);
	EXPECT_EQ(traveler.travelDestTownId, 0);
	EXPECT_TRUE(traveler.travelPhase.empty());
	((*engine).*accessMember(PartyHuntTick {}))(bot(support));
	ASSERT_TRUE(s_partyHuntMembers.contains(hunt));
	// Finish the journey off-world, then wake from the other side of the barrier.
	ASSERT_TRUE(engine->hibernateBot(leader));
	chief.travelPhase = "arrived";
	((*engine).*accessMember(AdvanceTravel {}))(chief, 500);
	EXPECT_EQ(chief.townId, script.townId);
	EXPECT_FALSE(chief.pendingHuntAfterTravel);
	EXPECT_EQ(chief.state, BotAIState::HUNTING);
	EXPECT_EQ(chief.huntPhase, HuntPhase::PREPARING);
	ASSERT_TRUE(engine->wakeBot(support));
	((*engine).*accessMember(PartyHuntTick {}))(bot(support));
	EXPECT_EQ(bot(support).partyHuntId, hunt);
	((*engine).*accessMember(Dissolve {}))(hunt, "fixture");
}

TEST_F(BotHibernation, VirtualDissolutionReturnsOnlyInactiveRecruitToRoster) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	formGroup(false);
	s_partyWasInactive[support] = true;
	s_partyWasInactive[third] = false;
	for (auto id : {support, third}) s_partyLeaderId[id] = players.front()->getID();
	ASSERT_TRUE(engine->hibernateBot(leader));
	((*engine).*accessMember(DissolveVirtual {}))(hunt, "virtual_leaving_timer");
	ASSERT_FALSE(s_partyHuntMembers.contains(hunt));
	for (auto id : {support, third}) {
		EXPECT_FALSE(s_partyWasInactive.contains(id));
		EXPECT_FALSE(s_partyLeaderId.contains(id));
		EXPECT_EQ(bot(id).partyHuntId, 0);
		EXPECT_TRUE(bot(id).hibernated);
		ASSERT_TRUE(engine->wakeBot(id));
		ASSERT_TRUE(engine->hibernateBot(id));
		EXPECT_EQ(bot(id).active, id == third);
		EXPECT_EQ(bot(id).hibernated, id == third);
		EXPECT_FALSE(s_reclaimToInactive.contains(id));
	}
	EXPECT_TRUE(bot(leader).hibernated);
}

TEST_F(BotHibernation, RecruitedMembersSleepAndResumeTogetherBeforeReturningToInactivity) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	s_reclaimToInactive.insert(leader);
	s_reclaimToInactive.insert(support);
	formGroup(true);
	EXPECT_FALSE(engine->hibernateBot(support));
	ASSERT_TRUE(engine->hibernateBot(leader));
	EXPECT_FALSE(s_partyAssembly.contains(assembly));
	for (auto id : {leader, support, third}) {
		ASSERT_TRUE(bot(id).hibernated);
		ASSERT_TRUE(bot(id).active);
		EXPECT_EQ(engine->getHibernatedBotPlayer(id), players.at(id - leader));
	}
	ASSERT_EQ(engine->getHibernatedBotGuidByName(bot(leader).name), leader);
	ASSERT_TRUE(engine->wakeBot(leader));
	const auto group = players.front()->getParty();
	ASSERT_TRUE(group);
	for (auto id : {leader, support, third}) {
		ASSERT_FALSE(bot(id).hibernated);
		ASSERT_TRUE(bot(id).active);
		const auto &p = players.at(id - leader);
		EXPECT_EQ(bot(id).getPlayer(), p);
		EXPECT_EQ(p->getParty(), group);
		EXPECT_EQ(p->getExperience(), 4200);
		EXPECT_EQ(p->getMoney(), 17);
	}
	// This time the party already exists in the world. A protected support
	// must veto before the current Party is dismantled or its leader leaves.
	setViewers(players.back(), 1);
	ASSERT_FALSE(engine->hibernateBot(leader));
	for (const auto &p : players) {
		EXPECT_EQ(p->getParty(), group);
		EXPECT_FALSE(bot(p->getGUID()).hibernated);
	}
	setViewers(players.back(), 0);
	((*engine).*accessMember(Dissolve {}))(hunt, "fixture");
	for (auto id : {leader, support}) {
		ASSERT_TRUE(engine->hibernateBot(id));
		EXPECT_FALSE(bot(id).active);
		EXPECT_FALSE(bot(id).hibernated);
	}
	ASSERT_TRUE(engine->hibernateBot(third));
	EXPECT_TRUE(bot(third).active);
	EXPECT_TRUE(bot(third).hibernated);
}

// The same plugin and character fixture underlie the public camera catalog.
// Protocols hold local, unconnected transports. No acceptor, reader or server
// is started. The human cast publisher completes in memory instead of SQL.
class CameraCatalogTest : public BotHibernation {
protected:
	static constexpr uint32_t humanId = 74111;
	asio::io_context io;
	std::vector<Connection_ptr> transports;
	std::shared_ptr<Player> human;
	std::vector<ProtocolGame_ptr> clients;
	IBotEngine *&slot = BotEngineLoader::getInstance().*accessMember(LoadedEngine {});
	std::unordered_map<ConfigKey_t, bool> &flags = g_configManager().*accessMember(CachedBooleans {});
	std::unordered_map<ConfigKey_t, int32_t> &limits = g_configManager().*accessMember(CachedNumbers {});
	const bool previousCast = g_configManager().getBoolean(CAST_ENABLED);
	const bool previousPlayerCast = g_configManager().getBoolean(ALLOW_PLAYER_CAST);
	const std::unordered_map<ConfigKey_t, int32_t> previousLimits = limits;
	CastPublisher::Executor originalPublisher;

	void SetUp() override {
		ASSERT_NO_FATAL_FAILURE(BotHibernation::SetUp());
		ASSERT_EQ(slot, nullptr);
		ASSERT_EQ(g_castPublisher().pendingCount(), 0u);
		originalPublisher = std::exchange(g_castPublisher().*accessMember(PublishExecutor {}),
			[](const CastPublisher::Operation &, std::function<void(bool)> done) { done(true); });
		flags[CAST_ENABLED] = true;
		flags[ALLOW_PLAYER_CAST] = true;
		limits[LIVESTREAM_CASTER_MIN_LEVEL] = 0;
		limits[LIVESTREAM_MAXIMUM_VIEWERS] = 1;
		limits[LIVESTREAM_PREMIUM_MAXIMUM_VIEWERS] = 1;
		limits[LIVESTREAM_MAXIMUM_VIEWERS_PER_IP] = 0;
		limits[CAST_MAX_VIEWERS] = 50;
		limits[CAST_MAX_VIEWERS_PER_IP] = 3;
		limits[CAST_MAX_WAKES_PER_MINUTE] = 3;
		limits[CAST_VIEWER_MAX_SESSION_SECONDS] = 1800;
		limits[CAST_VIEWER_RECONNECT_DELAY_SECONDS] = 60;
		slot = engine.get();
	}

	void TearDown() override {
		if (human) {
			human->setCastBroadcasting(false);
			g_livestream().stopBroadcast(human, true);
			g_livestream().applyState(human, {});
			(*human).*accessMember(SessionClient {}) = nullptr;
			g_game().removePlayer(human);
			for (const auto &client : clients) (*client).*accessMember(SessionPlayer {}) = nullptr;
		}
		if (slot == engine.get()) slot = nullptr;
		flags[CAST_ENABLED] = previousCast;
		flags[ALLOW_PLAYER_CAST] = previousPlayerCast;
		limits = previousLimits;
		if (originalPublisher) {
			g_castPublisher().*accessMember(PublishExecutor {}) = std::move(originalPublisher);
		}
		BotHibernation::TearDown();
	}

	ProtocolGame_ptr protocol(uint32_t ip = 0x7f000001) {
		transports.push_back(std::make_shared<Connection>(io, nullptr));
		// Avoid querying a remote endpoint on a deliberately unconnected socket.
		(*transports.back()).*accessMember(FixtureIp {}) = ip;
		return std::make_shared<ProtocolGame>(transports.back());
	}

	ProtocolGame_ptr connectHuman() {
		if (!human) {
			human = std::make_shared<Player>(nullptr);
			human->setGroup(std::make_shared<Group>());
			human->setTown(std::make_shared<Town>(1));
			human->setGUID(humanId);
			human->setName("Catalog Broadcaster");
			human->setID();
			human->setOnline(true);
			human->discardPersistence();
			g_game().addPlayer(human);
		}
		auto client = protocol();
		clients.push_back(client);
		(*client).*accessMember(SessionPlayer {}) = human;
		((*client).*accessMember(ReplaceSession {}))();
		return client;
	}

	void startStream(const std::string &password = "") {
		LivestreamState live;
		live.broadcast = true;
		live.password = password;
		g_livestream().applyState(human, live);
	}
};

TEST_F(CameraCatalogTest, ActiveCamerasSurviveHibernationAndWakeButNotDeactivation) {
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	EXPECT_TRUE(CameraCatalog::capture().bots.empty());
	players.front()->setCastBroadcasting(true);
	players.back()->setCastBroadcasting(true);
	bot(third).active = false; // stale broadcaster still registered in the engine
	const std::vector<uint32_t> onlyLeader {leader};
	EXPECT_EQ(CameraCatalog::capture().bots, onlyLeader);
	ASSERT_TRUE(engine->hibernateBot(leader));
	ASSERT_TRUE(bot(leader).hibernated);
	EXPECT_FALSE(players.front()->isCastBroadcasting());
	const auto priorWakeOverride = s_forceWakeGuid;
	EXPECT_EQ(CameraCatalog::capture().bots, onlyLeader);
	EXPECT_EQ(s_forceWakeGuid, priorWakeOverride);
	EXPECT_TRUE(bot(leader).hibernated); // Listing must not wake the subject.
	ASSERT_TRUE(engine->wakeBot(leader));
	EXPECT_EQ(CameraCatalog::capture().bots, onlyLeader);
	players.front()->setCastBroadcasting(false);
	EXPECT_TRUE(CameraCatalog::capture().bots.empty());
	players.front()->setCastBroadcasting(true);
	ASSERT_TRUE(engine->deactivateBot(leader));
	EXPECT_TRUE(CameraCatalog::capture().bots.empty());
	bot(third).active = true;
	EXPECT_EQ(CameraCatalog::capture().bots, std::vector<uint32_t> {third});
}

TEST_F(CameraCatalogTest, AdmissionRejectsDisabledAndOverBudgetWakes) {
	// The admitted viewer receives the vocation of every visible player in the map packet.
	if (g_vocations().getVocations().empty()) {
		ASSERT_TRUE(g_vocations().loadFromXml());
	}
	for (const auto &player : players) {
		ASSERT_TRUE(player->setVocation(1));
		(*player).*accessMember(FixtureAccount {}) = std::make_shared<Account>(player->getGUID());
	}
	ASSERT_NO_FATAL_FAILURE(placeInWorld());
	players.front()->setCastBroadcasting(true);
	ASSERT_TRUE(engine->hibernateBot(support));
	ASSERT_TRUE(bot(support).hibernated);

	constexpr uint32_t sourceIp = 0x0a0b0c0d;
	flags[CAST_ENABLED] = false;
	EXPECT_TRUE(CameraCatalog::capture().bots.empty());
	const auto disabled = protocol(sourceIp);
	disabled->botCameraLogin(bot(support).name, CLIENTOS_LINUX);
	EXPECT_TRUE(bot(support).hibernated);
	EXPECT_EQ(players.at(1)->getRealCastViewerCount(), 0U);

	flags[CAST_ENABLED] = true;
	limits[CAST_MAX_VIEWERS] = 2;
	limits[CAST_MAX_VIEWERS_PER_IP] = 2;
	limits[CAST_MAX_WAKES_PER_MINUTE] = 0;
	const auto wakeLimited = protocol(sourceIp + 2);
	wakeLimited->routeViewerLogin("@cast", bot(support).name, "", CLIENTOS_LINUX);
	EXPECT_EQ(s_forceWakeGuid, 0U);
	auto &bed = state(Beds {})[support];
	bed.bedPos = bot(support).currentPos;
	bed.untilMs = OTSYS_TIME() + 60000;
	// A denied request must not exempt a later ordinary wake from bed sleep.
	ASSERT_FALSE(engine->wakeBot(support));
	EXPECT_TRUE(bot(support).hibernated);
	EXPECT_EQ(players.at(1)->getRealCastViewerCount(), 0U);
	limits[CAST_MAX_WAKES_PER_MINUTE] = 3;

	const auto admitted = protocol(sourceIp);
	admitted->botCameraLogin(bot(leader).name, CLIENTOS_LINUX);
	ASSERT_EQ(players.front()->getRealCastViewerCount(), 1U);

	limits[CAST_MAX_VIEWERS] = 1;
	const auto globallyLimited = protocol(sourceIp + 1);
	globallyLimited->botCameraLogin(bot(support).name, CLIENTOS_LINUX);
	EXPECT_EQ(s_forceWakeGuid, 0U);
	EXPECT_TRUE(bot(support).hibernated);
	EXPECT_EQ(players.at(1)->getRealCastViewerCount(), 0U);

	limits[CAST_MAX_VIEWERS] = 2;
	limits[CAST_MAX_VIEWERS_PER_IP] = 1;
	const auto sourceLimited = protocol(sourceIp);
	sourceLimited->botCameraLogin(bot(support).name, CLIENTOS_LINUX);
	EXPECT_EQ(s_forceWakeGuid, 0U);
	EXPECT_TRUE(bot(support).hibernated);
	EXPECT_EQ(players.at(1)->getRealCastViewerCount(), 0U);

	const auto allowed = protocol(sourceIp + 3);
	allowed->routeViewerLogin("@cast", bot(support).name, "", CLIENTOS_LINUX);
	EXPECT_FALSE(bot(support).hibernated);
	EXPECT_EQ(players.at(1)->getRealCastViewerCount(), 1U);
	EXPECT_EQ(s_forceWakeGuid, 0U);
	((*allowed).*accessMember(ReleaseSession {}))();
	((*disabled).*accessMember(ReleaseSession {}))();
	((*wakeLimited).*accessMember(ReleaseSession {}))();
	((*globallyLimited).*accessMember(ReleaseSession {}))();
	((*sourceLimited).*accessMember(ReleaseSession {}))();
	((*admitted).*accessMember(ReleaseSession {}))();
}

TEST_F(CameraCatalogTest, HumanModalitiesFollowTheCurrentOptionAndStopIndependently) {
	connectHuman();
	const auto before = std::time(nullptr);
	const auto empty = CameraCatalog::capture();
	EXPECT_GE(empty.generatedAt, before);
	EXPECT_LE(empty.generatedAt, std::time(nullptr));
	EXPECT_TRUE(empty.bots.empty());
	EXPECT_TRUE(empty.cast.empty());
	EXPECT_TRUE(empty.livestream.empty());
	human->setCastBroadcasting(true);
	startStream("fixture");
	const std::vector<uint32_t> onlyHuman {humanId};
	const auto both = CameraCatalog::capture();
	EXPECT_TRUE(both.allowPlayerCast);
	EXPECT_EQ(both.cast, onlyHuman);
	EXPECT_EQ(both.livestream, onlyHuman);
	flags[CAST_ENABLED] = false;
	const auto castDisabled = CameraCatalog::capture();
	EXPECT_FALSE(castDisabled.allowPlayerCast);
	EXPECT_TRUE(castDisabled.bots.empty());
	EXPECT_TRUE(castDisabled.cast.empty());
	EXPECT_EQ(castDisabled.livestream, onlyHuman);
	flags[CAST_ENABLED] = true;
	flags[ALLOW_PLAYER_CAST] = false;
	const auto disabled = CameraCatalog::capture();
	EXPECT_FALSE(disabled.allowPlayerCast);
	EXPECT_TRUE(disabled.cast.empty());
	EXPECT_EQ(disabled.livestream, onlyHuman);
	flags[ALLOW_PLAYER_CAST] = true;
	g_livestream().stopBroadcast(human, false);
	const auto castOnly = CameraCatalog::capture();
	EXPECT_TRUE(castOnly.livestream.empty());
	EXPECT_EQ(castOnly.cast, onlyHuman);
	human->setCastBroadcasting(false);
	EXPECT_TRUE(CameraCatalog::capture().cast.empty());
}

TEST_F(CameraCatalogTest, ListingDoesNotBypassPasswordCapacityOrSessionEnd) {
	connectHuman();
	startStream("fixture");
	ASSERT_EQ(CameraCatalog::capture().livestream, std::vector<uint32_t> {humanId});
	auto &live = g_livestream();
	const auto viewer = protocol();
	const auto second = protocol();
	std::string reason;
	EXPECT_FALSE(live.canWatch(human, viewer, "invalid", reason));
	ASSERT_TRUE(live.canWatch(human, viewer, "fixture", reason)) << reason;
	live.addViewer(human, viewer, true);
	EXPECT_FALSE(live.canWatch(human, second, "fixture", reason));
	live.removeViewer(viewer, true);
	EXPECT_TRUE(live.canWatch(human, second, "fixture", reason)) << reason;
	live.stopBroadcast(human, true);
	EXPECT_FALSE(live.canWatch(human, second, "fixture", reason));
	EXPECT_TRUE(CameraCatalog::capture().livestream.empty());
}

TEST_F(CameraCatalogTest, ReleasingTheOldSessionCannotHideItsReplacement) {
	const auto former = connectHuman();
	startStream("old");
	human->setCastBroadcasting(true);
	const auto current = connectHuman();
	const auto takeover = CameraCatalog::capture();
	EXPECT_TRUE(takeover.cast.empty());
	EXPECT_TRUE(takeover.livestream.empty());
	startStream("new");
	human->setCastBroadcasting(true);
	((*former).*accessMember(ReleaseSession {}))();
	const auto published = CameraCatalog::capture();
	EXPECT_EQ(published.cast, std::vector<uint32_t> {humanId});
	EXPECT_EQ(published.livestream, std::vector<uint32_t> {humanId});
	std::string reason;
	const auto viewer = protocol();
	EXPECT_FALSE(g_livestream().canWatch(human, viewer, "old", reason));
	EXPECT_TRUE(g_livestream().canWatch(human, viewer, "new", reason)) << reason;
	((*current).*accessMember(ReleaseSession {}))();
	const auto ended = CameraCatalog::capture();
	EXPECT_TRUE(ended.cast.empty());
	EXPECT_TRUE(ended.livestream.empty());
}

TEST_F(CameraCatalogTest, ReopeningAfterReconnectKeepsLivestreamPreferences) {
	const auto former = connectHuman();
	auto &live = g_livestream();
	live.setInitialState(human, "locked", "Expedicao", 39);
	const auto reopen = [&] {
		auto state = live.getState(human);
		state.broadcast = true;
		live.applyState(human, state);
	};
	reopen();
	const auto viewer = protocol();
	std::string reason;
	ASSERT_TRUE(live.canWatch(human, viewer, "locked", reason)) << reason;

	const auto replacement = connectHuman();
	EXPECT_FALSE(live.isBroadcasting(human));
	EXPECT_TRUE(CameraCatalog::capture().livestream.empty());
	EXPECT_FALSE(live.canWatch(human, viewer, "locked", reason));
	reopen();
	((*former).*accessMember(ReleaseSession {}))();
	EXPECT_FALSE(live.canWatch(human, viewer, "", reason));
	EXPECT_FALSE(live.canWatch(human, viewer, "wrong", reason));
	EXPECT_TRUE(live.canWatch(human, viewer, "locked", reason)) << reason;
	EXPECT_EQ(live.getDescription(human), "Expedicao");
	const auto &sessions = live.*accessMember(LivestreamSessions {});
	EXPECT_EQ(sessions.at(humanId).liveRecord, 39U);

	// A disconnect can also release the old protocol before its replacement arrives.
	((*replacement).*accessMember(ReleaseSession {}))();
	connectHuman();
	EXPECT_FALSE(live.isBroadcasting(human));
	reopen();
	EXPECT_FALSE(live.canWatch(human, viewer, "", reason));
	EXPECT_TRUE(live.canWatch(human, viewer, "locked", reason)) << reason;
	EXPECT_EQ(live.getDescription(human), "Expedicao");
	EXPECT_EQ(sessions.at(humanId).liveRecord, 39U);
}

TEST_F(CameraCatalogTest, StaleHumanBroadcastsDisappearWithoutAnOnlineClient) {
	connectHuman();
	startStream();
	human->setCastBroadcasting(true);
	human->setOnline(false);
	const auto offline = CameraCatalog::capture();
	EXPECT_TRUE(offline.cast.empty());
	EXPECT_TRUE(offline.livestream.empty());
	human->setOnline(true);
	(*human).*accessMember(SessionClient {}) = nullptr;
	const auto detached = CameraCatalog::capture();
	EXPECT_TRUE(detached.cast.empty());
	EXPECT_TRUE(detached.livestream.empty());
}
} // namespace
