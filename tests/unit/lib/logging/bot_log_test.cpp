#include "pch.hpp"

#include <gtest/gtest.h>

#include "lib/logging/bot_log.hpp"
#include "utils/tools.hpp"
#include "injection_fixture.hpp"

class BotLogTest : public ::testing::Test {
protected:
	InMemoryLogger &start(const std::string &level) {
		botlog::setLevel(level);
		botlog::setBotsLoaded(false);
		return dynamic_cast<InMemoryLogger &>(DI::get<Logger>()).reset();
	}

	void TearDown() override {
		botlog::setLevel("info");
		botlog::setBotsLoaded(false);
	}

private:
	InjectionFixture fixture_ {};
};

TEST_F(BotLogTest, InfoHidesWhatOneBotDoes) {
	auto &logger = start("info");
	botlog::debug("bot {} walks", 1);
	botlog::info("{} bots loaded", 500);
	botlog::warn("file {} is missing", "x");

	EXPECT_EQ(logger.logCount(), 2);
	EXPECT_TRUE(logger.hasLogEntry("info", "500 bots loaded"));
	EXPECT_TRUE(logger.hasLogEntry("warning", "file x is missing"));
}

TEST_F(BotLogTest, DebugShowsItInEveryBuild) {
	auto &logger = start("debug");
	botlog::debug("bot {} walks", 1);

	EXPECT_EQ(botlog::getLevel(), "debug");
	EXPECT_EQ(logger.logCount(), 1);
}

TEST_F(BotLogTest, OffHidesErrorsToo) {
	auto &logger = start("off");
	botlog::error("broken");

	EXPECT_EQ(logger.logCount(), 0);
}

TEST_F(BotLogTest, AnUnknownNameKeepsTheLevel) {
	start("Debug");
	EXPECT_FALSE(botlog::setLevel("chatty"));
	EXPECT_FALSE(botlog::setLevel(""));
	EXPECT_EQ(botlog::getLevel(), "debug");

	EXPECT_TRUE(botlog::setLevel("warn"));
	EXPECT_EQ(botlog::getLevel(), "warning");
}

TEST_F(BotLogTest, SlowWarnsOnlyWhenNoticeableAndNotWhileTheBotsLoad) {
	auto &logger = start("info");
	botlog::slow(900, "during the start");
	EXPECT_EQ(logger.logCount(), 0);

	botlog::setBotsLoaded(true);
	botlog::slow(botlog::kSlowWarnMs - 1, "short");
	EXPECT_EQ(logger.logCount(), 0);

	botlog::slow(botlog::kSlowWarnMs, "long");
	EXPECT_TRUE(logger.hasLogEntry("warning", "long"));
}
