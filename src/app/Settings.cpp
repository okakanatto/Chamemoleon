#include "Settings.hpp"

#include "Editor.hpp"
#include "File.hpp"
#include "core/Ini.hpp"
#include "core/Slider.hpp"

#include <shlobj.h>

#include <algorithm>
#include <charconv>
#include <vector>

namespace {

constexpr wchar_t fileName[] = L"Chamemoleon.ini";
constexpr size_t recentCount = 10;
constexpr const char *keyNames[Settings::shortcutCount] = { "start_stop", "slower", "faster", "previous_heading", "next_heading", "top", "minimize" };

struct Entry {
	const char *section;
	const char *key;
	std::string value;
};

// 書く形。並びは、いつも同じ
std::vector<Entry> Entries(const Settings &settings) {
	const auto window = [](const std::optional<Placement> &place) {
		return !place ? std::string() : std::to_string(place->left) + "," + std::to_string(place->top) + "," + std::to_string(place->width) + "," + std::to_string(place->height);
	};
	std::vector<Entry> entries = {
		{ "view", "font", settings.font },
		{ "view", "wrap", settings.wrap ? "1" : "0" },
		{ "view", "line_number", settings.lineNumbers ? "1" : "0" },
		{ "view", "status_bar", settings.statusBar ? "1" : "0" },
		{ "view", "symbol", settings.symbols ? "1" : "0" },
		{ "view", "theme", !settings.dark ? "" : *settings.dark ? "dark" : "light" },
		{ "edit", "size", std::to_string(settings.edit.size) },
		{ "edit", "transparency", std::to_string(settings.edit.transparency) },
		{ "edit", "window", window(settings.edit.window) },
		{ "cue", "size", std::to_string(settings.cue.size) },
		{ "cue", "transparency", std::to_string(settings.cue.transparency) },
		{ "cue", "speed", std::to_string(settings.speed) },
		{ "cue", "window", window(settings.cue.window) },
	};
	for (size_t i = 0; i < settings.keys.size(); i++) {
		entries.push_back({ "key", keyNames[i], KeyName(settings.keys[i]) });
	}
	return entries;
}

// コンマで区切った整数。1つでも読めなければ空
std::vector<int> Numbers(const std::string &text) {
	std::vector<int> numbers;
	const char *at = text.data();
	const char *const end = at + text.size();
	while (true) {
		int number = 0;
		const auto [next, error] = std::from_chars(at, end, number);
		if (error != std::errc() || (next != end && *next != ',')) {
			return {};
		}
		numbers.push_back(number);
		if (next == end) {
			return numbers;
		}
		at = next + 1;
	}
}

// まだなければ、空の中身を返す。あるのに読めなければ、何も返さない
std::optional<Ini> Read(const std::wstring &path) {
	std::string bytes;
	const DWORD error = ReadAll({ path, GENERIC_READ, shareAll, OPEN_EXISTING }, bytes);
	if (error && error != ERROR_FILE_NOT_FOUND) {
		return std::nullopt;
	}
	return Ini(bytes);
}

// 入れ替えの途中を読んで、ほかの窓の設定を失わないよう、読むときも、読んで書くときも、ほかの窓を待たせる
constexpr wchar_t turn[] = L"Chamemoleon.Settings";

// 読み直して、変えて、書く。できなければ false
template <typename Change>
bool Rewrite(const std::wstring &path, const Change &change) {
	const Exclusive exclusive(turn);
	std::optional<Ini> ini = Read(path);
	if (!ini) {
		return false;
	}
	const std::string before = ini->Text();
	change(*ini);
	return ini->Text() == before || !Store(path, ini->Text()).error;
}

std::vector<std::wstring> RecentIn(const Ini &ini) {
	std::vector<std::wstring> files;
	for (size_t i = 1; i <= recentCount; i++) {
		if (std::wstring file = Wide(ini.Find("recent", std::to_string(i)).value_or("")); !file.empty()) {
			files.push_back(std::move(file));
		}
	}
	return files;
}

}

std::wstring Settings::Path() {
	std::wstring folder = ProgramPath();
	folder.resize(folder.rfind(L'\\') + 1);
	// ファイルを足せるかを、足さずに調べる
	const HANDLE writable = CreateFileW(folder.c_str(), FILE_ADD_FILE, shareAll, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (writable != INVALID_HANDLE_VALUE) {
		CloseHandle(writable);
		return folder + fileName;
	}
	wchar_t *local = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
		folder = std::wstring(local) + L"\\Chamemoleon\\";
		CreateDirectoryW(folder.c_str(), nullptr);
	}
	CoTaskMemFree(local);
	return folder + fileName;
}

Settings Settings::Load(const std::wstring &path) {
	const Exclusive exclusive(turn);
	Settings settings;
	const Ini ini = Read(path).value_or(Ini({}));
	const auto flag = [&](const char *key, bool &value) {
		if (const auto text = ini.Find("view", key); text == "0" || text == "1") {
			value = text == "1";
		}
	};
	const auto number = [&](const char *section, const char *key, const Slider &range, int &value) {
		if (const std::vector<int> found = Numbers(ini.Find(section, key).value_or("")); found.size() == 1 && found[0] >= range.minimum && found[0] <= range.maximum) {
			value = range.Fit(found[0]);
		}
	};
	const auto window = [&](const char *section, std::optional<Placement> &place) {
		if (const std::vector<int> found = Numbers(ini.Find(section, "window").value_or("")); found.size() == 4 && found[2] > 0 && found[3] > 0) {
			place = { found[0], found[1], found[2], found[3] };
		}
	};
	settings.font = ini.Find("view", "font").value_or("");
	flag("wrap", settings.wrap);
	flag("line_number", settings.lineNumbers);
	flag("status_bar", settings.statusBar);
	flag("symbol", settings.symbols);
	if (const auto theme = ini.Find("view", "theme"); theme == "dark" || theme == "light") {
		settings.dark = theme == "dark";
	}
	number("edit", "size", sizeSlider, settings.edit.size);
	number("edit", "transparency", transparencySlider, settings.edit.transparency);
	window("edit", settings.edit.window);
	number("cue", "size", sizeSlider, settings.cue.size);
	number("cue", "transparency", transparencySlider, settings.cue.transparency);
	number("cue", "speed", speedSlider, settings.speed);
	window("cue", settings.cue.window);
	for (size_t i = 0; i < settings.keys.size(); i++) {
		settings.keys[i] = ParseKey(ini.Find("key", keyNames[i]).value_or("")).value_or(settings.keys[i]);
	}
	return settings;
}

bool Settings::Save(const std::wstring &path, const Settings &before) const {
	const std::vector<Entry> now = Entries(*this);
	const std::vector<Entry> old = Entries(before);
	return Rewrite(path, [&](Ini &ini) {
		for (size_t i = 0; i < now.size(); i++) {
			if (now[i].value != old[i].value || (now[i].section == std::string_view("key") && !ini.Find("key", now[i].key))) {
				ini.Set(now[i].section, now[i].key, now[i].value);
			}
		}
	});
}

std::vector<std::wstring> Settings::Recent(const std::wstring &path) {
	const Exclusive exclusive(turn);
	return RecentIn(Read(path).value_or(Ini({})));
}

void Settings::AddRecent(const std::wstring &path, const std::wstring &file) {
	Rewrite(path, [&](Ini &ini) {
		std::vector<std::wstring> files = RecentIn(ini);
		std::erase_if(files, [&](const std::wstring &each) { return SamePath(each, file); });
		files.insert(files.begin(), file);
		for (size_t i = 0; i < std::min(files.size(), recentCount); i++) {
			ini.Set("recent", std::to_string(i + 1), Utf8(files[i]));
		}
	});
}

void Settings::ClearRecent(const std::wstring &path) {
	Rewrite(path, [](Ini &ini) {
		for (size_t i = RecentIn(ini).size(); i > 0; i--) {
			ini.Set("recent", std::to_string(i), "");
		}
	});
}
