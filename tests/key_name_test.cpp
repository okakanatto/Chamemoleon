#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "core/KeyName.hpp"

TEST_CASE("名前とキーを行き来する") {
	for (const char *name : { "Ctrl+Alt+S", "Ctrl+Shift+P", "Alt+F4", "F1", "F24", "Shift+F12", "Ctrl+0", "Ctrl+Alt+Shift+PageDown", "Alt+Left", "Ctrl+Space" }) {
		CAPTURE(name);
		const auto key = ParseKey(name);
		REQUIRE(key);
		CHECK(KeyName(*key) == name);
	}
	CHECK(ParseKey(" ctrl + ALT + s ") == Key{ 'S', true, true, false });
	CHECK(ParseKey("Shift+Ctrl+a") == Key{ 'A', true, false, true });
	CHECK(ParseKey("f10") == Key{ 0x79, false, false, false });
}

TEST_CASE("読めない名前と、文字を打てなくなる組み合わせは断る") {
	for (const char *name : { "", "+", "Ctrl", "Ctrl+", "+S", "Ctrl+Alt+", "Ctrl+Ctrl+S", "Win+S", "Ctrl+あ", "Ctrl+SS", "F0", "F25", "Ctrl+?", "S", "Shift+S", "Space", "Shift+1", "Home" }) {
		CAPTURE(name);
		CHECK_FALSE(ParseKey(name));
	}
}
