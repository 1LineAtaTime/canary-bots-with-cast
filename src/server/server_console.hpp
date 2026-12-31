/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (c) 2019-present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */
#pragma once

class Player;

// Commands typed into the server's own console.
//
// A line runs the same talkaction a GM runs in the game, sent by a stand-in admin that is not on the map. Its
// messages are printed here. Commands that need a character on the map are refused; the list is in
// data/scripts/lib/console_commands.lua.
//
// consoleCommands in config.lua: "auto" reads only a real terminal, "on" also a pipe or a file, "off" nothing.
class ServerConsole {
public:
	ServerConsole() = default;

	ServerConsole(const ServerConsole &) = delete;
	ServerConsole &operator=(const ServerConsole &) = delete;

	static ServerConsole &getInstance();

	// Starts to read, once the server is online.
	void start();
	// True once something reads the standard input: nothing else may wait on it.
	static bool isReading();

	// Runs one line. Dispatcher thread only.
	void execute(const std::string &line);

	// Printed whatever logLevel is, line by line.
	static void print(const std::string &text);

	// From data/scripts/lib/console_commands.lua: how many arguments a command needs to work without a
	// character, by its first argument where that matters.
	struct Command {
		static constexpr int NEVER = -1;
		int minArguments = 0;
		phmap::flat_hash_map<std::string, int> byFirstArgument;

		bool works(const std::string &param) const;
	};
	using Commands = phmap::flat_hash_map<std::string, Command>;

	// From data/scripts/lib/console_help.lua: what "help" shows for a command.
	struct HelpEntry {
		std::string word;
		std::string arguments; // "<player>, <amount>, [reason]": the ones in [] can be left out
		std::string text;

		int neededArguments() const;
	};
	struct HelpGroup {
		std::string title;
		std::vector<HelpEntry> entries;
	};
	using Help = std::vector<HelpGroup>;

	// Both replace the whole list (called again by /reload scripts).
	void setCommands(Commands &&commands);
	void setHelp(Help &&groups);

	// The words that contain what was typed, or else those with at most two wrong letters.
	static std::vector<std::string> similarWords(const std::string &typed, const std::vector<std::string> &words);

private:
	void runTalkAction(const std::string &line);
	void help(const std::vector<std::string> &args);
	void printUnknown(const std::string &typed) const;
	const HelpEntry* findHelp(const std::string &word) const;
	std::string usage(const std::string &word) const;
	void online() const;
	void log(const std::vector<std::string> &args) const;
	void shutdown(const std::vector<std::string> &args);
	void shutdownStep(uint32_t minutesLeft);

	Commands m_commands;
	Help m_help;
	uint64_t m_shutdownEvent = 0;
};

constexpr auto g_serverConsole = ServerConsole::getInstance;
