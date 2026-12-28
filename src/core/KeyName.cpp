#include "KeyName.hpp"

#include <algorithm>
#include <cctype>

namespace {

struct Name {
	const char *text;
	int code;
};
constexpr Name names[] = {
	{ "Space", 0x20 }, { "PageUp", 0x21 }, { "PageDown", 0x22 }, { "End", 0x23 }, { "Home", 0x24 },
	{ "Left", 0x25 }, { "Up", 0x26 }, { "Right", 0x27 }, { "Down", 0x28 }, { "Insert", 0x2D }, { "Delete", 0x2E },
};
constexpr int firstFunction = 0x70;		// F1
constexpr int functions = 24;

bool Same(std::string_view a, std::string_view b) {
	return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

bool Function(int code) {
	return code >= firstFunction && code < firstFunction + functions;
}

// 修飾キーを除いた、1つのキー。知らなければ0
int Code(std::string_view text) {
	if (text.size() == 1 && std::isalnum(static_cast<unsigned char>(text[0]))) {
		return std::toupper(static_cast<unsigned char>(text[0]));
	}
	for (const Name &each : names) {
		if (Same(text, each.text)) {
			return each.code;
		}
	}
	for (int i = 0; i < functions; i++) {
		if (Same(text, "F" + std::to_string(i + 1))) {
			return firstFunction + i;
		}
	}
	return 0;
}

}

std::optional<Key> ParseKey(std::string_view name) {
	Key key;
	while (true) {
		const size_t plus = name.find('+');
		std::string_view part = name.substr(0, plus);
		part.remove_prefix(std::min(part.find_first_not_of(' '), part.size()));
		part = part.substr(0, part.find_last_not_of(' ') + 1);
		if (plus == name.npos) {
			key.code = Code(part);
			break;
		}
		bool *const held = Same(part, "Ctrl") ? &key.control : Same(part, "Alt") ? &key.alt : Same(part, "Shift") ? &key.shift : nullptr;
		if (!held || *held) {
			return std::nullopt;
		}
		*held = true;
		name.remove_prefix(plus + 1);
	}
	if (!key.code || (!key.control && !key.alt && !Function(key.code))) {
		return std::nullopt;
	}
	return key;
}

std::string KeyName(const Key &key) {
	std::string text = std::string(key.control ? "Ctrl+" : "") + (key.alt ? "Alt+" : "") + (key.shift ? "Shift+" : "");
	if (Function(key.code)) {
		return text + "F" + std::to_string(key.code - firstFunction + 1);
	}
	for (const Name &each : names) {
		if (each.code == key.code) {
			return text + each.text;
		}
	}
	return text + static_cast<char>(key.code);
}
