#pragma once
#include <optional>
#include <string>
#include <string_view>

// キーの組み合わせ。code は、Windowsの仮想キーの番号
struct Key {
	int code = 0;
	bool control = false;
	bool alt = false;
	bool shift = false;
	bool operator==(const Key &) const = default;
};

// 「Ctrl+Alt+S」のような名前と行き来する。大文字と小文字、+ の前後の空白は問わない。
// 知らない名前と、文字を打てなくなる組み合わせ（Ctrl も Alt もない文字など）は、空
std::optional<Key> ParseKey(std::string_view name);
std::string KeyName(const Key &key);
