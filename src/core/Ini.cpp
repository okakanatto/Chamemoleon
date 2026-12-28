#include "Ini.hpp"

namespace {

constexpr size_t npos = std::string_view::npos;

std::string_view Trim(std::string_view text) {
	constexpr std::string_view spaces = " \t\r";
	const size_t first = text.find_first_not_of(spaces);
	return first == npos ? std::string_view() : text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

bool Heading(std::string_view line) {
	const std::string_view text = Trim(line);
	return text.size() >= 2 && text.front() == '[' && text.back() == ']';
}

}

Ini::Ini(std::string_view text) {
	if (text.starts_with("\xEF\xBB\xBF")) {
		text.remove_prefix(3);		// BOM。メモ帳などが付ける
	}
	while (!text.empty()) {
		const size_t end = text.find('\n');
		std::string_view line = text.substr(0, end);
		if (line.ends_with('\r')) {
			line.remove_suffix(1);
		}
		lines.emplace_back(line);
		text.remove_prefix(end == npos ? text.size() : end + 1);
	}
}

std::optional<std::string> Ini::Find(std::string_view section, std::string_view key) const {
	const size_t start = Section(section);
	const size_t line = start == npos ? npos : Line(start, key);
	if (line == npos) {
		return std::nullopt;
	}
	const std::string_view text = lines[line];
	return std::string(Trim(text.substr(text.find('=') + 1)));
}

void Ini::Set(std::string_view section, std::string_view key, std::string_view value) {
	const std::string text = std::string(key) + "=" + std::string(value);
	size_t start = Section(section);
	if (start == npos) {
		lines.push_back("[" + std::string(section) + "]");
		start = lines.size();
	}
	if (const size_t line = Line(start, key); line != npos) {
		lines[line] = text;
		return;
	}
	size_t end = End(start);
	while (end > start && Trim(lines[end - 1]).empty()) {
		end--;		// 次のまとまりとの間の、空いた行の前に足す
	}
	lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(end), text);
}

std::string Ini::Text() const {
	std::string text;
	for (const std::string &line : lines) {
		text += line + "\r\n";
	}
	return text;
}

size_t Ini::Section(std::string_view name) const {
	for (size_t i = 0; i < lines.size(); i++) {
		if (const std::string_view text = Trim(lines[i]); Heading(text) && Trim(text.substr(1, text.size() - 2)) == name) {
			return i + 1;
		}
	}
	return npos;
}

size_t Ini::End(size_t start) const {
	while (start < lines.size() && !Heading(lines[start])) {
		start++;
	}
	return start;
}

size_t Ini::Line(size_t start, std::string_view key) const {
	for (size_t i = start; i < End(start); i++) {
		const std::string_view line = lines[i];
		if (const size_t equal = line.find('='); equal != npos && Trim(line.substr(0, equal)) == key) {
			return i;
		}
	}
	return npos;
}
