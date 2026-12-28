#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// 設定ファイル（ini）の中身。知らない項目、注釈、並びは、そのまま残す。文字はUTF-8
class Ini {
public:
	explicit Ini(std::string_view text = {});
	std::optional<std::string> Find(std::string_view section, std::string_view key) const;	// 前後の空白は除く
	void Set(std::string_view section, std::string_view key, std::string_view value);		// なければ、まとまりの終わりに足す
	std::string Text() const;

private:
	size_t Section(std::string_view name) const;	// まとまりの、見出しの次の行。なければ npos
	size_t End(size_t start) const;					// start から見て、まとまりの終わりの次の行
	size_t Line(size_t start, std::string_view key) const;	// まとまりの中で、その項目のある行。なければ npos

	std::vector<std::string> lines;
};
