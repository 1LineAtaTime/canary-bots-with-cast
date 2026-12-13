#include "creatures/players/grouping/groups.hpp"
#include "creatures/players/grouping/guild.hpp"
#include "creatures/players/player.hpp"
#include "database/database.hpp"
#include "game/bank/bank.hpp"
#include "game/bank/pending_settlements.hpp"
#include "game/scheduling/save_manager.hpp"
#include "io/functions/iologindata_load_player.hpp"
#include "io/functions/iologindata_save_player.hpp"
#include "io/iologindata.hpp"
#include "items/containers/container.hpp"
#include "items/item.hpp"
#include "items/items.hpp"
#include "map/town.hpp"

#include "settlement_player_fixture.hpp"

#include <gtest/gtest.h>

#ifndef USE_PRECOMPILED_HEADERS
	#include <chrono>
	#include <optional>
	#include <thread>
#endif

namespace {
class BankTransfer : public testing::Test {
protected:
	Database &database = g_database();
	size_t originalItemCount = 0;
	std::optional<ItemType> originalGold;
	std::optional<ItemType> originalBackpack;

	void SetUp() override {
		// Filters that include RepositoryDBTest skip the normal asset bootstrap.
		auto &items = Item::items.getItems();
		originalItemCount = items.size();
		if (items.size() <= ITEM_INBOX) items.resize(ITEM_INBOX + 1);
		if (!items[ITEM_BACKPACK].maxItems) {
			originalBackpack.emplace(std::move(items[ITEM_BACKPACK]));
			auto &bag = items[ITEM_BACKPACK];
			bag = ItemType{};
			bag.id = ITEM_BACKPACK;
			bag.maxItems = 20;
		}
		auto &gold = items[ITEM_GOLD_COIN];
		if (!gold.id || !gold.stackable) {
			originalGold.emplace(std::move(gold));
			gold = ItemType{};
			gold.id = ITEM_GOLD_COIN;
			gold.stackable = gold.movable = gold.pickupable = true;
		}

		ASSERT_TRUE(database.executeQuery("CREATE TEMPORARY TABLE players (id INT PRIMARY KEY, balance BIGINT UNSIGNED) ENGINE=InnoDB"));
		ASSERT_TRUE(database.executeQuery("CREATE TEMPORARY TABLE guilds (id INT PRIMARY KEY, balance BIGINT UNSIGNED CHECK (balance <= 200)) ENGINE=InnoDB"));
		ASSERT_TRUE(database.executeQuery("CREATE TEMPORARY TABLE server_config (config VARCHAR(50) PRIMARY KEY, value VARCHAR(256) NOT NULL) ENGINE=InnoDB"));
		for (const auto table : {"player_items", "player_inboxitems", "player_rewards", "player_depotitems"}) {
			ASSERT_TRUE(database.executeQuery(fmt::format(
				"CREATE TEMPORARY TABLE {} (player_id INT, pid INT, sid INT, itemtype INT, count INT, attributes BLOB, PRIMARY KEY (player_id, sid)) ENGINE=InnoDB", table)));
		}
		ASSERT_TRUE(database.executeQuery("CREATE TEMPORARY TABLE player_stash (player_id INT, item_id INT, item_count INT) ENGINE=InnoDB"));
		ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (1, 100)"));
		ASSERT_TRUE(database.executeQuery("INSERT INTO guilds VALUES (1, 40), (2, 195)"));
	}

	void TearDown() override {
		EXPECT_TRUE(database.executeQuery("DROP TEMPORARY TABLE IF EXISTS server_config, guilds, players, player_items, player_inboxitems, player_rewards, player_depotitems, player_stash"));
		auto &items = Item::items.getItems();
		if (originalBackpack) items[ITEM_BACKPACK] = std::move(*originalBackpack);
		if (originalGold) items[ITEM_GOLD_COIN] = std::move(*originalGold);
		if (items.size() > originalItemCount) items.resize(originalItemCount);
	}

	void expectBalance(const std::string &table, uint32_t id, uint64_t expected) {
		const auto row = database.storeQuery(fmt::format("SELECT balance FROM {} WHERE id={}", table, id));
		ASSERT_TRUE(row);
		EXPECT_EQ(row->getNumber<uint64_t>("balance"), expected);
	}

	void expectCarriedGold(uint32_t guid, uint64_t expected) {
		const auto row = database.storeQuery(fmt::format(
			"SELECT COALESCE(SUM(count), 0) AS coins FROM player_items WHERE player_id={} AND itemtype={}", guid, ITEM_GOLD_COIN));
		ASSERT_TRUE(row);
		EXPECT_EQ(row->getNumber<uint64_t>("coins"), expected);
	}

	static void equipBackpack(const std::shared_ptr<Player> &player, uint16_t gold) {
		// Use the normal constructor so the configured nested-item limit applies.
		const auto backpack = Container::create(ITEM_BACKPACK);
		ASSERT_TRUE(backpack);
		std::static_pointer_cast<Cylinder>(player)->internalAddThing(CONST_SLOT_BACKPACK, backpack);
		if (gold) {
			const auto coins = Item::CreateItem(ITEM_GOLD_COIN, gold);
			ASSERT_TRUE(coins);
			backpack->addThing(coins);
		}
		ASSERT_EQ(player->getMoney(), gold);
	}

	static std::shared_ptr<Player> livePlayer(uint32_t guid = 1, uint64_t balance = 300) {
		const auto player = std::make_shared<Player>(nullptr);
		player->setGroup(std::make_shared<Group>());
		player->setTown(std::make_shared<Town>(1));
		player->setGUID(guid);
		player->setOnline(true);
		player->setBankBalance(balance);
		return player;
	}
};
}

TEST_F(BankTransfer, WritesLiveAndOfflineBalancesTogether) {
	const auto player = livePlayer();
	const auto guild = std::make_shared<Guild>(1, "Fixture Guild");
	guild->setBankBalance(5000);
	bool pending = true;
	{
		Bank source(player);
		const auto destination = std::make_shared<Bank>(guild);
		ASSERT_TRUE(source.transferTo(destination, 25, &pending));
	}
	EXPECT_FALSE(pending);
	expectBalance("players", 1, 275);
	expectBalance("guilds", 1, 65);
	EXPECT_EQ(player->getBankBalance(), 275);
	EXPECT_EQ(guild->getBankBalance(), 65);
}

TEST_F(BankTransfer, CreditsOfflinePlayerFromPersistedBalance) {
	ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (2, 60)"));
	ASSERT_TRUE(database.executeQuery(fmt::format("INSERT INTO player_items VALUES (2, 3, 101, {}, 40, '')", ITEM_GOLD_COIN)));
	const auto town = std::make_shared<Town>(1);
	const auto from = livePlayer();
	from->setTown(town);
	const auto to = std::make_shared<Player>();
	to->setGUID(2);
	to->setTown(town);
	to->setOnline(false);
	to->setBankBalance(5000);
	Bank source(from);
	ASSERT_TRUE(source.transferTo(std::make_shared<Bank>(to), 10));
	expectBalance("players", 1, 290);
	expectBalance("players", 2, 70);
	expectCarriedGold(2, 40);
	EXPECT_EQ(to->getBankBalance(), 70);
}

TEST_F(BankTransfer, FailedCreditRollsBackDebitAndReceipt) {
	const auto player = livePlayer();
	const auto guild = std::make_shared<Guild>(2, "Fixture Guild");
	guild->setBankBalance(195);
	Bank source(player);
	const auto destination = std::make_shared<Bank>(guild);
	bool pending = true;
	EXPECT_FALSE(source.transferTo(destination, 10, &pending));
	EXPECT_FALSE(pending);
	expectBalance("players", 1, 100);
	expectBalance("guilds", 2, 195);
	EXPECT_EQ(player->getBankBalance(), 300);
	EXPECT_EQ(guild->getBankBalance(), 195);
	EXPECT_FALSE(database.storeQuery("SELECT value FROM server_config"));
}

TEST_F(BankTransfer, MovesGoldBetweenOfflineGuilds) {
	const auto from = std::make_shared<Guild>(2, "Sender");
	const auto to = std::make_shared<Guild>(1, "Receiver");
	Bank source(from);
	ASSERT_TRUE(source.transferTo(std::make_shared<Bank>(to), 5));
	expectBalance("guilds", 2, 190);
	expectBalance("guilds", 1, 45);
	EXPECT_EQ(from->getBankBalance(), 190);
	EXPECT_EQ(to->getBankBalance(), 45);
}

TEST_F(BankTransfer, BusyPlayerReturnsPendingWithoutChangingEitherBalance) {
	const auto player = livePlayer();
	const auto guild = std::make_shared<Guild>(1, "Fixture Guild");
	guild->setBankBalance(40);
	Bank source(player);
	const auto destination = std::make_shared<Bank>(guild);
	const auto operation = PendingSettlements::newOperation();
	PendingSettlements::hold(player->getGUID(), operation);
	bool pending = false;
	EXPECT_FALSE(source.transferTo(destination, 10, &pending));
	PendingSettlements::release(player->getGUID(), operation);
	EXPECT_TRUE(pending);
	expectBalance("players", 1, 100);
	expectBalance("guilds", 1, 40);
	EXPECT_EQ(player->getBankBalance(), 300);
	EXPECT_EQ(guild->getBankBalance(), 40);
}

TEST_F(BankTransfer, DepositThenTransferPersistsExactlyFortyGoldWithoutAnotherSave) {
	ASSERT_TRUE(database.executeQuery("UPDATE players SET balance=0 WHERE id=1"));
	ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (2, 0)"));
	{
		const auto sender = livePlayer(1, 0);
		const auto receiver = livePlayer(2, 0);
		equipBackpack(sender, 40);
		equipBackpack(receiver, 0);
		ASSERT_TRUE(IOLoginDataSave::savePlayerItem(sender));
		ASSERT_TRUE(IOLoginDataSave::savePlayerItem(receiver));
		expectCarriedGold(1, 40);

		const auto source = std::make_shared<Bank>(sender);
		ASSERT_TRUE(source->deposit(source, 40));
		ASSERT_EQ(sender->getMoney(), 0);
		ASSERT_EQ(sender->getBankBalance(), 40);
		ASSERT_TRUE(source->transferTo(std::make_shared<Bank>(receiver), 40));
	}
	// Only the durable state is available after losing the in-memory objects.
	expectCarriedGold(1, 0);
	expectCarriedGold(2, 0);
	expectBalance("players", 1, 0);
	expectBalance("players", 2, 40);
	EXPECT_TRUE(database.storeQuery("SELECT 1 FROM server_config"));
}

TEST_F(BankTransfer, FailedCreditRestoresSavedCoinsAndBothBalances) {
	ASSERT_TRUE(database.executeQuery("UPDATE players SET balance=0 WHERE id=1"));
	ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (2, 0)"));
	ASSERT_TRUE(database.executeQuery("ALTER TABLE players ADD CHECK (id <> 2 OR balance=0)"));
	{
		const auto sender = livePlayer(1, 0);
		const auto receiver = livePlayer(2, 0);
		equipBackpack(sender, 40);
		ASSERT_TRUE(IOLoginDataSave::savePlayerItem(sender));
		const auto source = std::make_shared<Bank>(sender);
		ASSERT_TRUE(source->deposit(source, 40));
		EXPECT_FALSE(source->transferTo(std::make_shared<Bank>(receiver), 40));
		EXPECT_EQ(sender->getBankBalance(), 40);
		EXPECT_EQ(sender->getMoney(), 0);
		EXPECT_EQ(receiver->getBankBalance(), 0);
	}
	expectCarriedGold(1, 40);
	expectCarriedGold(2, 0);
	expectBalance("players", 1, 0);
	expectBalance("players", 2, 0);
	EXPECT_FALSE(database.storeQuery("SELECT 1 FROM server_config"));
}

TEST_F(BankTransfer, IncomingTransferAlsoPersistsRecipientsUnsavedWithdrawal) {
	ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (2, 25)"));
	{
		const auto sender = livePlayer(1, 100);
		const auto receiver = livePlayer(2, 25);
		equipBackpack(receiver, 0);
		ASSERT_TRUE(IOLoginDataSave::savePlayerItem(receiver));
		const auto destination = std::make_shared<Bank>(receiver);
		ASSERT_TRUE(destination->withdraw(receiver, 20));
		ASSERT_EQ(receiver->getMoney(), 20);
		Bank source(sender);
		ASSERT_TRUE(source.transferTo(destination, 40));
	}
	expectCarriedGold(1, 0);
	expectCarriedGold(2, 20);
	expectBalance("players", 1, 60);
	expectBalance("players", 2, 45);
}

TEST_F(BankTransfer, InventoryWriteFailurePreventsEitherBalanceFromChanging) {
	ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (2, 25)"));
	ASSERT_TRUE(database.executeQuery("ALTER TABLE player_items ADD CHECK (player_id <> 2)"));
	const auto sender = livePlayer(1, 100);
	const auto receiver = livePlayer(2, 25);
	equipBackpack(receiver, 0);
	Bank source(sender);
	EXPECT_FALSE(source.transferTo(std::make_shared<Bank>(receiver), 40));
	EXPECT_EQ(sender->getBankBalance(), 100);
	EXPECT_EQ(receiver->getBankBalance(), 25);
	expectBalance("players", 1, 100);
	expectBalance("players", 2, 25);
	EXPECT_FALSE(database.storeQuery("SELECT 1 FROM server_config"));
}

TEST_F(BankTransfer, PendingCharacterCannotMovePhysicalGoldButSameIdGuildCanTransfer) {
	const auto player = livePlayer();
	equipBackpack(player, 40);
	Bank source(player);
	const auto guild = std::make_shared<Guild>(1, "Fixture Guild");
	guild->setBankBalance(40);
	const auto account = std::make_shared<Bank>(guild);
	const auto operation = PendingSettlements::newOperation();
	PendingSettlements::hold(player->getGUID(), operation);
	EXPECT_FALSE(source.deposit(account, 40));
	EXPECT_FALSE(account->withdraw(player, 20));
	EXPECT_EQ(player->getMoney(), 40);
	EXPECT_EQ(guild->getBankBalance(), 40);
	Bank otherGuild(std::make_shared<Guild>(2, "Other Guild"));
	EXPECT_TRUE(otherGuild.transferTo(account, 5));
	PendingSettlements::release(player->getGUID(), operation);
	expectBalance("guilds", 1, 45);
	expectBalance("guilds", 2, 190);
}

TEST_F(BankTransfer, DelayedSaveBlocksBothDirectionsUntilItsGenerationIsDrained) {
	ASSERT_TRUE(database.executeQuery("INSERT INTO players VALUES (2, 25)"));
	auto &saves = g_saveManager();
	const auto oldSession = livePlayer(2, 25);
	oldSession->setBotPlayer(true);
	const auto operation = PendingSettlements::newOperation();
	// An unavailable checkpoint is retained for retry. No worker can send
	// this test's synthetic character to an external database.
	PendingSettlements::hold(2, operation);
	const bool queued = saves.savePlayer(oldSession);
	PendingSettlements::release(2, operation);
	ASSERT_TRUE(queued);
	ASSERT_EQ(saves.getPendingBotPlayer(2), oldSession);

	const auto first = std::make_shared<Bank>(livePlayer(1, 100));
	const auto second = std::make_shared<Bank>(livePlayer(2, 25));
	bool pending = false;
	EXPECT_FALSE(first->transferTo(second, 40, &pending));
	EXPECT_TRUE(pending);
	pending = false;
	EXPECT_FALSE(second->transferTo(first, 5, &pending));
	EXPECT_TRUE(pending);
	expectBalance("players", 1, 100);
	expectBalance("players", 2, 25);
	EXPECT_FALSE(database.storeQuery("SELECT 1 FROM server_config"));

	// Discard this test session, supersede the retained work, and wait for
	// the queue to retire its final generation before retrying the transfer.
	PendingSettlements::hold(2, operation);
	oldSession->discardPersistence();
	saves.saveBotPosition(2, Position{});
	PendingSettlements::release(2, operation);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (saves.hasPendingPlayerSave(2) && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_FALSE(saves.hasPendingPlayerSave(2));
	EXPECT_FALSE(saves.getPendingBotPlayer(2));
	ASSERT_TRUE(first->transferTo(second, 40, &pending));
	EXPECT_FALSE(pending);
	expectBalance("players", 1, 60);
	expectBalance("players", 2, 65);
}

namespace {
class SettlementSave : public test::SettlementPlayerFixture {
protected:
	void SetUp() override {
		ASSERT_NO_FATAL_FAILURE(SettlementPlayerFixture::SetUp());
		ASSERT_TRUE(db.executeQuery("CREATE TEMPORARY TABLE settlement_shape LIKE player_storage"));
		ASSERT_TRUE(db.executeQuery("CREATE TEMPORARY TABLE player_storage LIKE settlement_shape"));
		ASSERT_TRUE(db.executeQuery("DROP TEMPORARY TABLE settlement_shape"));
	}

	void TearDown() override {
		EXPECT_TRUE(db.executeQuery("DROP TEMPORARY TABLE IF EXISTS player_storage"));
		SettlementPlayerFixture::TearDown();
	}
};
}

TEST_F(SettlementSave, PendingOperationRejectsDirectCapturePersistAndSave) {
	sender->setBankBalance(40);
	const auto checkpoint = IOLoginData::capturePlayerSave(sender, sender->getLoginPosition());
	PendingSettlements::hold(senderId, operation);
	EXPECT_THROW(IOLoginData::capturePlayerSave(sender, sender->getLoginPosition()), DatabaseException);
	EXPECT_FALSE(IOLoginData::persistPlayerSave(checkpoint));
	EXPECT_FALSE(IOLoginData::savePlayer(sender));
	const auto blocked = db.storeQuery("SELECT balance FROM players WHERE id=81");
	ASSERT_TRUE(blocked);
	EXPECT_EQ(blocked->getNumber<uint64_t>("balance"), 0);
	PendingSettlements::release(senderId, operation);
	ASSERT_TRUE(IOLoginData::savePlayer(sender));
	const auto saved = db.storeQuery("SELECT balance FROM players WHERE id=81");
	ASSERT_TRUE(saved);
	EXPECT_EQ(saved->getNumber<uint64_t>("balance"), 40);
}

TEST_F(SettlementSave, CheckpointConfirmationRequiresFullCommit) {
	sender->setBotPlayer(true);
	sender->setLevel(15);
	sender->setBankBalance(40);
	auto checkpoint = IOLoginData::capturePlayerSave(sender, Position { 123, 456, 7 });
	// A committed login-only update did not save this character's progression.
	ASSERT_TRUE(db.executeQuery("UPDATE players SET save=0, experience=99 WHERE id=81"));
	bool full = true;
	ASSERT_TRUE(IOLoginData::persistPlayerSave(checkpoint, &full));
	EXPECT_FALSE(full);
	const auto partial = db.storeQuery("SELECT experience FROM players WHERE id=81");
	ASSERT_TRUE(partial);
	EXPECT_EQ(partial->getNumber<uint64_t>("experience"), 99U);

	ASSERT_TRUE(db.executeQuery("UPDATE players SET save=1 WHERE id=81"));
	checkpoint.statements.emplace_back("INSERT INTO players (id,name,account_id,conditions) VALUES (81,'Sender',91,'')");
	full = true;
	ASSERT_FALSE(IOLoginData::persistPlayerSave(checkpoint, &full));
	EXPECT_FALSE(full);
	const auto aborted = db.storeQuery("SELECT experience FROM players WHERE id=81");
	ASSERT_TRUE(aborted);
	EXPECT_EQ(aborted->getNumber<uint64_t>("experience"), 99U);

	checkpoint.statements.pop_back();
	sender->setLevel(16);
	ASSERT_TRUE(IOLoginData::persistPlayerSave(checkpoint, &full));
	EXPECT_TRUE(full);
	const auto saved = db.storeQuery("SELECT experience, level, balance, posx FROM players WHERE id=81");
	ASSERT_TRUE(saved);
	EXPECT_EQ(saved->getNumber<uint64_t>("experience"), sender->getExperience());
	EXPECT_EQ(saved->getNumber<uint32_t>("level"), 15U);
	EXPECT_EQ(saved->getNumber<uint64_t>("balance"), 40U);
	EXPECT_EQ(saved->getNumber<uint32_t>("posx"), 123U);
	ASSERT_TRUE(db.storeQuery("SELECT 1 FROM player_items WHERE player_id=81"));
}

TEST_F(SettlementSave, BotCheckpointRetryPreservesNewerStorageAndBalanceAtSameExperience) {
	constexpr uint32_t key = 701;
	const auto expectPersisted = [&](uint64_t experience, uint64_t balance, int32_t value) {
		const auto row = db.storeQuery("SELECT level, experience, balance FROM players WHERE id=81");
		ASSERT_TRUE(row);
		EXPECT_EQ(row->getNumber<uint64_t>("experience"), experience);
		EXPECT_EQ(row->getNumber<uint64_t>("balance"), balance);
		const auto reloaded = std::make_shared<Player>(nullptr);
		reloaded->setGUID(senderId);
		reloaded->setLevel(row->getNumber<uint32_t>("level"));
		IOLoginDataLoad::loadPlayerExperience(reloaded, row);
		IOLoginDataLoad::loadPlayerStorageMap(reloaded);
		EXPECT_EQ(reloaded->getExperience(), experience);
		EXPECT_EQ(reloaded->storage().get(key), value);
	};

	ASSERT_TRUE(db.executeQuery(fmt::format("INSERT INTO player_storage (player_id,`key`,`value`) VALUES ({},{},3)", senderId, key)));
	sender->setBotPlayer(true);
	sender->setID();
	ASSERT_FALSE(sender->isOffline());
	IOLoginDataLoad::loadPlayerExperience(sender, db.storeQuery("SELECT 42 AS experience"));
	ASSERT_EQ(sender->getExperience(), 42U);
	sender->setBankBalance(40);
	sender->storage().add(key, 5, true);
	ASSERT_TRUE(sender->storage().hasPendingChanges());
	auto first = IOLoginData::capturePlayerSave(sender, sender->getLoginPosition());

	// The bot keeps playing while the SQL worker owns the first snapshot.
	sender->setBankBalance(75);
	sender->storage().add(key, 9, true);
	const auto pending = sender->storage().delta();
	ASSERT_TRUE(pending.upserts.contains(key));

	// Fail after the storage upsert so the character row and storage must roll back together.
	first.statements.emplace_back("INSERT INTO players (id,name,account_id,conditions) VALUES (81,'Sender',91,'')");
	bool full = true;
	ASSERT_FALSE(IOLoginData::persistPlayerSave(first, &full));
	EXPECT_FALSE(full);
	expectPersisted(0, 0, 3);
	EXPECT_EQ(sender->storage().delta().revisions, pending.revisions);

	first.statements.pop_back();
	ASSERT_TRUE(IOLoginData::persistPlayerSave(first, &full));
	ASSERT_TRUE(full);
	IOLoginData::acknowledgePlayerSave(sender, first);
	expectPersisted(42, 40, 5);
	EXPECT_EQ(sender->storage().delta().revisions, pending.revisions);

	const auto next = IOLoginData::capturePlayerSave(sender, sender->getLoginPosition());
	EXPECT_EQ(next.storage.upserts, pending.upserts);
	// Later XP belongs to a future checkpoint, even if persistence is delayed.
	IOLoginDataLoad::loadPlayerExperience(sender, db.storeQuery("SELECT 67 AS experience"));
	ASSERT_EQ(sender->getExperience(), 67U);
	ASSERT_TRUE(IOLoginData::persistPlayerSave(next, &full));
	ASSERT_TRUE(full);
	IOLoginData::acknowledgePlayerSave(sender, next);
	EXPECT_FALSE(sender->storage().hasPendingChanges());
	expectPersisted(42, 75, 9);
}

TEST_F(SettlementSave, LoginOnlyCheckpointLeavesInventoryAndStashUntouched) {
	sender->setBotPlayer(true);
	const auto checkpoint = IOLoginData::capturePlayerSave(sender, Position { 123, 456, 7 });
	ASSERT_TRUE(db.executeQuery("UPDATE players SET save=0, lastlogin=99 WHERE id=81"));
	ASSERT_TRUE(db.executeQuery("INSERT INTO player_items (player_id,pid,sid,itemtype,count,attributes) VALUES (81,3,101,3031,7,'')"));
	ASSERT_TRUE(db.executeQuery("INSERT INTO player_stash (player_id,item_id,item_count) VALUES (81,3031,42)"));

	bool full = true;
	ASSERT_TRUE(IOLoginData::persistPlayerSave(checkpoint, &full));
	EXPECT_FALSE(full);
	const auto login = db.storeQuery("SELECT lastlogin FROM players WHERE id=81");
	ASSERT_TRUE(login);
	EXPECT_EQ(login->getNumber<uint64_t>("lastlogin"), 0U);
	const auto item = db.storeQuery("SELECT itemtype, count FROM player_items WHERE player_id=81 AND sid=101");
	ASSERT_TRUE(item);
	EXPECT_EQ(item->getNumber<uint32_t>("itemtype"), 3031U);
	EXPECT_EQ(item->getNumber<uint32_t>("count"), 7U);
	const auto stash = db.storeQuery("SELECT item_count FROM player_stash WHERE player_id=81 AND item_id=3031");
	ASSERT_TRUE(stash);
	EXPECT_EQ(stash->getNumber<uint32_t>("item_count"), 42U);
}
