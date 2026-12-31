#include "pch.hpp"

#include <gtest/gtest.h>

#include "lib/logging/console_screen.hpp"

using namespace console;
using Code = Key::Code;

namespace {
	void typeText(LineEditor &editor, std::u32string_view text) {
		for (const char32_t c : text) {
			editor.press({ Code::Character, c });
		}
	}

	// The test library would print the keys.
	bool sameKeys(const std::vector<Key> &keys, const std::vector<Key> &expected) {
		return std::ranges::equal(keys, expected);
	}
}

TEST(ConsoleScreenTest, ACommandIsTypedCorrectedAndSent) {
	LineEditor editor;
	typeText(editor, U"onlne");
	editor.press({ Code::Left });
	editor.press({ Code::Left });
	typeText(editor, U"i");
	EXPECT_EQ(editor.text(), U"online");
	editor.press({ Code::Home });
	editor.press({ Code::Delete });
	editor.press({ Code::End });
	editor.press({ Code::Backspace });
	EXPECT_EQ(editor.text(), U"nlin");
	const auto line = editor.press({ Code::Enter });
	ASSERT_TRUE(line.has_value());
	EXPECT_EQ(*line, U"nlin");
	EXPECT_TRUE(editor.text().empty());
	EXPECT_FALSE(editor.press({ Code::Enter }).has_value());
}

TEST(ConsoleScreenTest, TheUpAndDownKeysBringBackEarlierCommandsAndTheDraft) {
	LineEditor editor;
	for (const auto* line : { U"save", U"online", U"online" }) {
		typeText(editor, line);
		editor.press({ Code::Enter });
	}
	typeText(editor, U"ki");
	editor.press({ Code::Up });
	EXPECT_EQ(editor.text(), U"online");
	editor.press({ Code::Up });
	editor.press({ Code::Up });
	EXPECT_EQ(editor.text(), U"save");
	editor.press({ Code::Down });
	editor.press({ Code::Down });
	editor.press({ Code::Down });
	EXPECT_EQ(editor.text(), U"ki");
}

TEST(ConsoleScreenTest, ALongCommandNeverWraps) {
	LineEditor editor;
	typeText(editor, U"0123456789");
	ASSERT_EQ(editor.view(5).text, U"6789");
	EXPECT_TRUE(editor.view(5).cursor == 4);
	editor.press({ Code::Home });
	ASSERT_EQ(editor.view(5).text, U"01234");
	EXPECT_TRUE(editor.view(5).cursor == 0);
	EXPECT_EQ(render({}, &editor, 8), "\r\x1b[K> 01234\x1b[5D");
	EXPECT_TRUE(editor.view(0).text.empty());
}

TEST(ConsoleScreenTest, APlayerSTextCannotSteerTheTerminal) {
	EXPECT_EQ(clean("a\x1b[2Jb\tc\x07"), "a?[2Jb    c?");
	EXPECT_EQ(clean("\xC2\x9B"
	             "31m")
	      , "?31m"); // the same sequence as one character
	EXPECT_EQ(clean("K\xF6nig"), "K\xC3\xB6nig"); // Latin-1, as the client sends it
	EXPECT_EQ(clean("K\xC3\xB6nig"), "K\xC3\xB6nig");
}

TEST(ConsoleScreenTest, LinesKeepTheirOrderAndAnswersCanComeFirst) {
	LineQueue queue(10);
	queue.push("one\r\ntwo\n", Color::Normal, false);
	queue.push("answer", Color::Green, true);
	EXPECT_EQ(queue.size(), 3);
	const auto answers = queue.take(10, true);
	ASSERT_EQ(answers.size(), 1);
	EXPECT_TRUE(answers[0].text == "answer");
	const auto lines = queue.take(1, false);
	ASSERT_EQ(lines.size(), 1);
	EXPECT_TRUE(lines[0].text == "one");
	EXPECT_EQ(queue.take(10, false)[0].text, "two");
}

TEST(ConsoleScreenTest, TheOldestLinesGoWhenNobodyReadsThem) {
	LineQueue queue(2);
	for (const auto* line : { "one", "two", "three", "four" }) {
		queue.push(line, Color::Normal, false);
	}
	const auto lines = queue.take(10, false);
	EXPECT_EQ(lines.size(), 3);
	EXPECT_EQ(lines[0].text, "--- 2 lines were not shown here ---");
	ASSERT_EQ(lines[1].text, "three");
	EXPECT_TRUE(lines[2].text == "four");
}

TEST(ConsoleScreenTest, KeysOfAUnixTerminal) {
	KeyDecoder decoder;
	EXPECT_TRUE(sameKeys(decoder.decode("a\x1b[A\x1b[3~\r\x7f"), { { Code::Character, U'a' }, { Code::Up }, { Code::Delete }, { Code::Enter }, { Code::Backspace } }));
	EXPECT_TRUE(decoder.decode("\xC3").empty());
	EXPECT_TRUE(sameKeys(decoder.decode("\xB6"), { { Code::Character, 0xF6 } }));
	EXPECT_TRUE(sameKeys(decoder.decode("\x1b"), { { Code::Escape } }));
}
