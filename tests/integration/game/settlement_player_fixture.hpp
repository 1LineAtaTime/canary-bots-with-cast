#pragma once

#include "creatures/players/grouping/groups.hpp"
#include "creatures/players/player.hpp"
#include "creatures/players/vocations/vocation.hpp"
#include "database/database.hpp"
#include "game/bank/pending_settlements.hpp"
#include "io/functions/iologindata_load_player.hpp"
#include "io/functions/iologindata_save_player.hpp"
#include "items/containers/container.hpp"
#include "map/town.hpp"

#include <gtest/gtest.h>

namespace test {
class SettlementPlayerFixture : public testing::Test {
protected:
	static constexpr uint32_t senderId = 81;
	Database &db = g_database();
	const PendingSettlements::Operation operation = PendingSettlements::newOperation();
	std::shared_ptr<Player> sender;
	std::shared_ptr<Container> backpack;

	void SetUp() override {
		// Mirror the actual schema for the full checkpoint, but limit every
		// write to this test connection's temporary tables.
		for (const auto table : tables) {
			ASSERT_TRUE(db.executeQuery(fmt::format("CREATE TEMPORARY TABLE settlement_shape LIKE {}", table)));
			ASSERT_TRUE(db.executeQuery(fmt::format("CREATE TEMPORARY TABLE {} LIKE settlement_shape", table)));
			ASSERT_TRUE(db.executeQuery("DROP TEMPORARY TABLE settlement_shape"));
		}
		// MariaDB 11.4 loses a reinserted PK on rollback only for TEMPORARY
		// InnoDB tables. Keep the real uniqueness rule and give each version
		// its own physical key so undo matches a regular player_items table.
		ASSERT_TRUE(db.executeQuery(
			"ALTER TABLE player_items DROP PRIMARY KEY, "
			"ADD COLUMN fixture_row_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY, "
			"ADD UNIQUE KEY (player_id,pid,sid)"));
		ASSERT_TRUE(db.executeQuery("INSERT INTO accounts (id,name,password,creation,coins_transferable) VALUES (91,'Store Account','',1,25)"));
		ASSERT_TRUE(db.executeQuery("INSERT INTO players (id, name, account_id, conditions) VALUES (81,'Sender',91,'')"));
		if (g_vocations().getVocations().empty()) {
			ASSERT_TRUE(g_vocations().loadFromXml());
		}
		sender = std::make_shared<Player>(nullptr);
		sender->setName("Sender");
		sender->setGUID(senderId);
		sender->setGroup(std::make_shared<Group>());
		sender->setTown(std::make_shared<Town>(1));
		ASSERT_TRUE(sender->setVocation(1));
		ASSERT_TRUE(sender->setAccount(91));
		sender->setOnline(true);
		backpack = Container::create(ITEM_BACKPACK);
		ASSERT_TRUE(backpack);
		std::static_pointer_cast<Cylinder>(sender)->internalAddThing(CONST_SLOT_BACKPACK, backpack);
	}

	void TearDown() override {
		PendingSettlements::release(senderId, operation);
		EXPECT_TRUE(db.executeQuery("DROP TEMPORARY TABLE IF EXISTS settlement_shape"));
		for (const auto table : tables) {
			EXPECT_TRUE(db.executeQuery(fmt::format("DROP TEMPORARY TABLE IF EXISTS {}", table)));
		}
	}

private:
	static constexpr const char* tables[] = {
		"accounts", "coins_transactions", "players", "player_items", "player_inboxitems",
		"player_stash", "player_spells", "player_kills", "player_charms", "player_depotitems",
		"player_rewards", "player_prey", "player_taskhunt", "player_storage",
		"player_bosstiary", "player_wheeldata", "forge_history"
	};
};
}
