#include "pch.hpp"

#include <gtest/gtest.h>

#include "server/server_console.hpp"

using Command = ServerConsole::Command;

TEST(ServerConsoleTest, ANumberCountsTheArguments) {
	EXPECT_TRUE((Command { 0, {} }.works("")));
	EXPECT_FALSE((Command { Command::NEVER, {} }.works("Someone")));

	const Command named { 1, {} };
	EXPECT_FALSE(named.works(""));
	EXPECT_FALSE(named.works(" , "));
	EXPECT_TRUE(named.works("Someone"));

	const Command third { 3, {} };
	EXPECT_FALSE(third.works("99999,1"));
	EXPECT_TRUE(third.works("99999, 1, Someone"));
}

TEST(ServerConsoleTest, ATableGoesByTheFirstWord) {
	const Command command { 0, { { "goto", Command::NEVER }, { "points", 2 } } };
	EXPECT_FALSE(command.works("goto,somewhere"));
	EXPECT_FALSE(command.works("GOTO somewhere"));
	EXPECT_FALSE(command.works("points"));
	EXPECT_TRUE(command.works("points,Someone"));
	EXPECT_TRUE(command.works("list"));
	EXPECT_TRUE(command.works(""));
}

TEST(ServerConsoleTest, AStarIsEveryOtherWord) {
	const Command command { 0, { { "list", 0 }, { "*", Command::NEVER } } };
	EXPECT_TRUE(command.works("list darashia"));
	EXPECT_FALSE(command.works("17"));
	EXPECT_FALSE(command.works(""));
}

TEST(ServerConsoleTest, TwoWordsWinOverOne) {
	const Command command { 0, { { "reset", 0 }, { "reset bewitched", Command::NEVER } } };
	EXPECT_FALSE(command.works("reset bewitched"));
	EXPECT_TRUE(command.works("reset undead_jester"));
}

TEST(ServerConsoleTest, ArgumentsInBracketsCanBeLeftOut) {
	const auto needed = [](const std::string &arguments) {
		return ServerConsole::HelpEntry { "/word", arguments, "" }.neededArguments();
	};
	EXPECT_EQ(needed(""), 0);
	EXPECT_EQ(needed("[minutes]"), 0);
	EXPECT_EQ(needed("<player>"), 1);
	EXPECT_EQ(needed("<player>, <amount>, [reason]"), 2);
	EXPECT_EQ(needed("list|points[,player]|shop,<player>"), 1);
	EXPECT_EQ(needed("<hour>[:minute]"), 1);
}

TEST(ServerConsoleTest, SimilarWords) {
	const std::vector<std::string> words { "/botspawn", "/botvotes", "/cavebot", "/kick", "help" };
	using Words = std::vector<std::string>;
	EXPECT_EQ(ServerConsole::similarWords("/botsvotes", words), (Words { "/botvotes" }));
	EXPECT_EQ(ServerConsole::similarWords("bot", words), (Words { "/botspawn", "/botvotes", "/cavebot" }));
	EXPECT_EQ(ServerConsole::similarWords("kcik", words), (Words { "/kick" }));
	EXPECT_TRUE(ServerConsole::similarWords("/x", words).empty());
	EXPECT_TRUE(ServerConsole::similarWords("something", words).empty());
}
