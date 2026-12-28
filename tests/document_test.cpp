// 本物の窓で、本文の表示と、ファイルの読み書きを確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "app/Document.hpp"
#include "app/Paint.hpp"

#include <Scintilla.h>
#include <aclapi.h>
#include <ole2.h>
#include <sddl.h>
#include <winioctl.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <vector>

using codec::Encoding;
using codec::Eol;
using codec::Format;

// 1回だけ、これ以上の大きさのメモリーを取れなくする。allowed は、その前に取らせる回数
static size_t refusedSize = SIZE_MAX;
static int allowed = 0;

void *operator new(size_t size) {
	if (size >= refusedSize && allowed-- == 0) {
		allowed = 0;
		refusedSize = SIZE_MAX;
		throw std::bad_alloc();
	}
	if (void *const memory = HeapAlloc(GetProcessHeap(), 0, size)) {
		return memory;
	}
	throw std::bad_alloc();
}

void operator delete(void *memory) noexcept {
	HeapFree(GetProcessHeap(), 0, memory);
}

void operator delete(void *memory, size_t) noexcept {
	HeapFree(GetProcessHeap(), 0, memory);
}

namespace {

std::filesystem::path root;		// この検査だけで使うフォルダー

// 本体の代わりに、知らせを受け取る窓
class Parent {
public:
	Parent() {
		WNDCLASSW windowClass = {};
		windowClass.lpfnWndProc = Procedure;
		windowClass.hInstance = GetModuleHandleW(nullptr);
		windowClass.lpszClassName = L"DocumentTestParent";
		RegisterClassW(&windowClass);
		hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 800, 600, nullptr, nullptr, windowClass.hInstance, nullptr);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	}
	~Parent() {
		if (hwnd) {
			DestroyWindow(hwnd);
		}
	}

	HWND hwnd = nullptr;
	Document *document = nullptr;
	int refreshes = 0;
	int wheels = 0;
	int commands = 0;

private:
	static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
		if (auto *const self = reinterpret_cast<Parent *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
			switch (message) {
			case WM_NOTIFY:
				if (self->document && reinterpret_cast<const NMHDR *>(lParam)->hwndFrom == self->document->Window()) {
					self->refreshes += self->document->Notify(*reinterpret_cast<const SCNotification *>(lParam)) ? 1 : 0;
				}
				return 0;
			case WM_MOUSEWHEEL:
				self->wheels++;
				return 0;
			case WM_COMMAND:
				self->commands++;
				return 0;
			}
		}
		return DefWindowProcW(hwnd, message, wParam, lParam);
	}
};

struct Fixture {
	Parent parent;
	Document document{ parent.hwnd };

	Fixture() {
		parent.document = &document;
		REQUIRE(document.Window());
		document.Place({ 0, 0, 500, 400 });
	}

	std::string Text() const {
		std::string text(static_cast<size_t>(document.Send(SCI_GETLENGTH)), '\0');
		document.Send(SCI_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
		return text;
	}
	void Insert(const std::string &text) {
		document.Send(SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(text.c_str()));
	}
	void Type(char ch) {
		SendMessageW(document.Window(), WM_CHAR, static_cast<unsigned char>(ch), 1);
	}
	// キーを押す。文字の知らせも、キーボードから打ったときと同じように送る
	void Press(int key, bool ctrl = false, bool shift = false, bool alt = false) {
		BYTE before[256] = {};
		GetKeyboardState(before);
		BYTE state[256] = {};
		state[VK_CONTROL] = ctrl ? 0x80 : 0;
		state[VK_SHIFT] = shift ? 0x80 : 0;
		state[VK_MENU] = alt ? 0x80 : 0;
		SetKeyboardState(state);
		constexpr LPARAM extended = 1 << 24;	// 矢印のキー。付けないと、テンキーとみなされる
		SendMessageW(document.Window(), alt ? WM_SYSKEYDOWN : WM_KEYDOWN, static_cast<WPARAM>(key), 1 | (key >= VK_PRIOR && key <= VK_DELETE ? extended : 0));
		if (ctrl && key >= 'A' && key <= 'Z') {
			SendMessageW(document.Window(), WM_CHAR, static_cast<WPARAM>(key - 'A' + 1), 1);
		} else if (key == VK_RETURN) {
			SendMessageW(document.Window(), WM_CHAR, ctrl ? L'\n' : L'\r', 1);
		}
		SetKeyboardState(before);
	}
};

void WriteBytes(const std::filesystem::path &path, const std::string &bytes) {
	std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string ReadBytes(const std::filesystem::path &path) {
	std::ifstream file(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(file), {} };
}

size_t CountFiles(const std::filesystem::path &folder) {
	return static_cast<size_t>(std::distance(std::filesystem::directory_iterator(folder), {}));
}

bool Has(const std::filesystem::path &path, DWORD attribute) {
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & attribute) != 0;
}

bool CanOpen(const std::filesystem::path &path, DWORD disposition) {
	const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, disposition, 0, nullptr);
	return file != INVALID_HANDLE_VALUE && CloseHandle(file);
}

bool HasStyle(HWND hwnd, LONG_PTR style) {
	return (GetWindowLongPtrW(hwnd, GWL_STYLE) & style) != 0;
}

std::filesystem::path NewFolder(const wchar_t *name) {
	const auto folder = root / name;
	std::filesystem::create_directories(folder);
	return folder;
}

std::string Bytes(const std::wstring &text, UINT codePage) {
	std::string bytes(text.size() * 4, '\0');
	bytes.resize(static_cast<size_t>(WideCharToMultiByte(codePage, 0, text.data(), static_cast<int>(text.size()), bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr)));
	return bytes;
}

std::string Utf16Bytes(const std::wstring &text, bool bigEndian) {
	std::string bytes = bigEndian ? "\xFE\xFF" : "\xFF\xFE";
	for (const wchar_t ch : text) {
		const char low = static_cast<char>(ch & 0xFF);
		const char high = static_cast<char>(ch >> 8);
		bytes += bigEndian ? high : low;
		bytes += bigEndian ? low : high;
	}
	return bytes;
}

void SetClipboard(const std::wstring &text) {
	const size_t size = (text.size() + 1) * sizeof(wchar_t);
	const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
	REQUIRE(memory);
	std::memcpy(GlobalLock(memory), text.c_str(), size);
	GlobalUnlock(memory);
	// ほかのソフトがつかんでいることがある
	for (int i = 0; !OpenClipboard(nullptr); i++) {
		REQUIRE(i < 50);
		Sleep(20);
	}
	EmptyClipboard();
	SetClipboardData(CF_UNICODETEXT, memory);
	CloseClipboard();
}

std::string Repeat(const std::string &text, int count) {
	std::string out;
	for (int i = 0; i < count; i++) {
		out += text;
	}
	return out;
}

// 折り返すたびに長さの変わる、番号つきの段落
std::string Paragraphs(int count) {
	std::string text;
	for (int i = 1; i <= count; i++) {
		text += std::to_string(i) + ". " + Repeat("まず現状の課題を共有し、対応方針を相談する。", 1 + i % 7) + "\r\n";
	}
	return text;
}

// Wineに日本語のフォントの代わりを登録していないと、英数字の幅が0になる
bool NoFont(const Document &document) {
	const bool missing = document.Send(SCI_TEXTWIDTH, STYLE_DEFAULT, reinterpret_cast<LPARAM>("99")) < 4;
	if (missing) {
		MESSAGE("この環境には、本文のフォントがない");
	}
	return missing;
}

bool OnWine() {
	return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
}

}

TEST_CASE("開いて保存すると、バイトまで同じになる") {
	const auto folder = NewFolder(L"roundtrip");
	const auto path = folder / L"議題.txt";
	struct Case {
		const char *name;
		Encoding encoding;
		bool bom;
	};
	for (const Case &c : { Case{ "UTF-8", Encoding::Utf8, false }, Case{ "UTF-8 BOM", Encoding::Utf8, true }, Case{ "UTF-16LE", Encoding::Utf16Le, true },
			Case{ "UTF-16BE", Encoding::Utf16Be, true }, Case{ "Shift_JIS", Encoding::ShiftJis, false } }) {
		for (const Eol eol : { Eol::CrLf, Eol::Lf, Eol::Cr }) {
			CAPTURE(c.name);
			CAPTURE(static_cast<int>(eol));
			const std::wstring line = eol == Eol::CrLf ? L"\r\n" : eol == Eol::Lf ? L"\n" : L"\r";
			const std::wstring text = L"# 本日の流れ" + line + L"・表示、ソース　①～\t￥\\~" + line + line + L"ｱｲｳ end" + line;
			const std::string bytes = c.encoding == Encoding::Utf8 ? (c.bom ? "\xEF\xBB\xBF" : "") + Bytes(text, CP_UTF8)
				: c.encoding == Encoding::ShiftJis ? Bytes(text, 932)
				: Utf16Bytes(text, c.encoding == Encoding::Utf16Be);
			WriteBytes(path, bytes);

			Fixture f;
			REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
			CHECK(f.Text() == Bytes(text, CP_UTF8));
			CHECK((f.document.Format() == Format{ c.encoding, c.bom, eol }));
			CHECK(f.document.Exact());
			CHECK_FALSE(f.document.Modified());
			CHECK(f.document.Name() == L"議題.txt");
			CHECK_FALSE(f.document.Send(SCI_CANUNDO));

			CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
			CHECK(ReadBytes(path) == bytes);

			// 打った改行と文字だけが加わる
			f.document.GoToLine(3);
			f.Type('a');
			f.Press(VK_RETURN);
			CHECK(f.document.Modified());
			CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
			CHECK_FALSE(f.document.Modified());
			Fixture again;
			REQUIRE(again.document.Open(path.wstring()) == ERROR_SUCCESS);
			CHECK(again.Text() == Bytes(L"# 本日の流れ" + line + L"・表示、ソース　①～\t￥\\~" + line + L"a" + line + line + L"ｱｲｳ end" + line, CP_UTF8));
			CHECK((again.document.Format() == Format{ c.encoding, c.bom, eol }));
			CHECK(CountFiles(folder) == 1);
		}
	}
}

TEST_CASE("改行の混在、NUL、空のファイルも、そのまま保つ") {
	const auto path = NewFolder(L"raw") / L"raw.txt";
	for (const std::string &bytes : { std::string("a\r\nb\nc\rd\r\n"), std::string("a\0b\n\0", 5), std::string(), std::string("\n"), std::string("\x1B[0m\x7F") }) {
		WriteBytes(path, bytes);
		Fixture f;
		REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
		CHECK(f.Text() == bytes);
		CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
		CHECK(ReadBytes(path) == bytes);
	}
}

TEST_CASE("新規は、UTF-8（BOMなし）とCRLFで保存する") {
	const auto folder = NewFolder(L"new");
	const auto path = folder / L"新規.txt";
	Fixture f;
	CHECK(f.document.Blank());
	CHECK_FALSE(f.document.Modified());
	CHECK(f.document.Name() == L"無題");
	CHECK(f.document.Path().empty());
	f.Insert("あ");
	CHECK_FALSE(f.document.Blank());
	CHECK(f.document.Modified());
	f.Press(VK_RETURN);
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(ReadBytes(path) == "あ\r\n");
	CHECK(f.document.Path() == path.wstring());
	CHECK(CountFiles(folder) == 1);

	// 書いて全部消した無題は、未保存とみなさない
	Fixture empty;
	empty.Type('a');
	CHECK(empty.document.Modified());
	empty.Press(VK_BACK);
	CHECK(empty.document.Blank());
	CHECK_FALSE(empty.document.Modified());

	// まだないファイルの名前を付けたもの
	Fixture named;
	named.document.SetPath((folder / L"まだない.txt").wstring());
	CHECK(named.document.Name() == L"まだない.txt");
	CHECK_FALSE(named.document.Blank());
	CHECK_FALSE(named.document.Modified());
}

TEST_CASE("改行の種類を変えて保存すると、本文もそろい、元に戻すと種類も戻る") {
	const auto path = NewFolder(L"eol") / L"eol.txt";
	WriteBytes(path, "a\r\nb\nc\r\n");
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	CHECK(f.document.Save(path.wstring(), { Encoding::Utf16Le, true, Eol::Lf }).error == ERROR_SUCCESS);
	CHECK(ReadBytes(path) == Utf16Bytes(L"a\nb\nc\n", false));
	CHECK(f.Text() == "a\nb\nc\n");
	CHECK((f.document.Format() == Format{ Encoding::Utf16Le, true, Eol::Lf }));
	CHECK_FALSE(f.document.Modified());

	f.Press('Z', true);
	CHECK(f.Text() == "a\r\nb\nc\r\n");
	CHECK(f.document.Format().eol == Eol::CrLf);
	CHECK(f.document.Send(SCI_GETEOLMODE) == SC_EOL_CRLF);
	CHECK(f.document.Modified());
	f.Press('Y', true);
	CHECK(f.Text() == "a\nb\nc\n");
	CHECK(f.document.Format().eol == Eol::Lf);
	CHECK_FALSE(f.document.Modified());
}

TEST_CASE("表せない文字があれば、保存しない") {
	const auto path = NewFolder(L"missing") / L"sjis.txt";
	const std::string bytes = Bytes(L"売上\r\n", 932);
	WriteBytes(path, bytes);
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	f.document.GoToLine(2);
	f.Insert("é と 😀");
	const std::string text = f.Text();

	Document::Saved saved = f.document.Save(path.wstring(), f.document.Format());
	CHECK_FALSE(saved.Ok());
	CHECK(saved.error == ERROR_SUCCESS);
	CHECK(saved.missing == 2);
	CHECK(saved.first == std::strlen("売上\r\n"));
	f.document.GoTo(saved.first);
	CHECK(f.document.Send(SCI_GETSELECTIONSTART) == static_cast<LRESULT>(saved.first));
	CHECK(f.document.Send(SCI_GETSELECTIONEND) == static_cast<LRESULT>(saved.first + std::strlen("é")));

	// 改行をそろえるときも、位置は今の本文で数える
	const auto other = path.parent_path() / L"other.txt";
	saved = f.document.Save(other.wstring(), { Encoding::ShiftJis, false, Eol::Lf });
	CHECK(saved.missing == 2);
	CHECK(saved.first == std::strlen("売上\r\n"));

	CHECK(f.Text() == text);
	CHECK((f.document.Format() == Format{ Encoding::ShiftJis, false, Eol::CrLf }));
	CHECK(f.document.Path() == path.wstring());
	CHECK(f.document.Modified());
	CHECK(ReadBytes(path) == bytes);
	CHECK(CountFiles(path.parent_path()) == 1);
}

TEST_CASE("開けないときは、何も変えない") {
	const auto folder = NewFolder(L"open");
	const auto path = folder / L"a.txt";
	WriteBytes(path, "a\nb");
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	f.Insert("x");
	CHECK(f.document.Open((folder / L"ない.txt").wstring()) == ERROR_FILE_NOT_FOUND);
	CHECK(f.document.Open(folder.wstring()) == ERROR_ACCESS_DENIED);

	const auto big = folder / L"big.txt";
	{
		const HANDLE file = CreateFileW(big.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
		DWORD got = 0;
		DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &got, nullptr);
		LARGE_INTEGER size = {};
		size.QuadPart = 0x80000000LL;
		CHECK(SetFilePointerEx(file, size, nullptr, FILE_BEGIN));
		CHECK(SetEndOfFile(file));
		CloseHandle(file);
	}
	CHECK(f.document.Open(big.wstring()) == ERROR_FILE_TOO_LARGE);
	std::filesystem::remove(big);

	CHECK(f.Text() == "xa\nb");
	CHECK(f.document.Path() == path.wstring());
	CHECK(f.document.Format().eol == Eol::Lf);
	CHECK(f.document.Modified());
	CHECK(f.document.Send(SCI_CANUNDO));
}

TEST_CASE("メモリーが足りなくても、ファイルを壊さず、壊れた本文を残さない") {
	const auto path = NewFolder(L"memory") / L"a.txt";
	const std::string bytes = Repeat("a\n", 256 * 1024);
	WriteBytes(path, bytes);
	Fixture f;
	const auto lines = [&] { return f.document.Send(SCI_GETLINECOUNT); };

	// 入れる場所がなければ、今の本文のまま、続けて書ける
	f.Type('a');
	refusedSize = bytes.size() * 3 / 2;
	CHECK(f.document.Open(path.wstring()) == ERROR_NOT_ENOUGH_MEMORY);
	CHECK(refusedSize == SIZE_MAX);
	CHECK(f.document.Path().empty());
	f.Type('b');
	CHECK(f.Text() == "ab");

	// 行の情報は、本文の2倍の大きさになる。入れ替えの途中なので、空の無題にする
	refusedSize = bytes.size() * 3 / 2;
	allowed = 1;
	CHECK(f.document.Open(path.wstring()) == ERROR_NOT_ENOUGH_MEMORY);
	CHECK(refusedSize == SIZE_MAX);
	CHECK(f.document.Blank());
	CHECK(lines() == 1);
	f.Type('a');
	f.Press(VK_RETURN);
	f.Press(VK_TAB);
	CHECK(f.Text() == "a\r\n\t");
	f.Press('Z', true);

	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	CHECK(lines() == 256 * 1024 + 1);
	refusedSize = bytes.size();
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_NOT_ENOUGH_MEMORY);
	CHECK(refusedSize == SIZE_MAX);
	CHECK(ReadBytes(path) == bytes);
	CHECK(f.Text() == bytes);
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(ReadBytes(path) == bytes);
}

TEST_CASE("判別できないファイルは、読み取り専用で開き、保存しない") {
	const auto path = NewFolder(L"unknown") / L"unknown.txt";
	const std::string bytes = "ok\r\n\xFF\xFD\x80\r\n";
	WriteBytes(path, bytes);
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	CHECK_FALSE(f.document.Exact());
	const std::string text = f.Text();
	f.Type('a');
	CHECK(f.Text() == text);
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_NO_UNICODE_TRANSLATION);
	CHECK(ReadBytes(path) == bytes);

	// 文字コードを選んで開き直すと、書けるようになる
	WriteBytes(path, Utf16Bytes(L"議題", false).substr(2));
	REQUIRE(f.document.Open(path.wstring(), Encoding::Utf16Le) == ERROR_SUCCESS);
	CHECK(f.document.Exact());
	CHECK(f.Text() == "議題");
	f.Type('a');
	CHECK(f.Text() == "a議題");
}

TEST_CASE("書き込めないファイルは、元のまま残る") {
	const auto folder = NewFolder(L"denied");
	const auto path = folder / L"a.txt";
	const std::string bytes = "original\r\n";
	WriteBytes(path, bytes);
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	f.Insert("changed ");

	SUBCASE("読み取り専用") {
		SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY);
		if (CanOpen(path, OPEN_EXISTING)) {
			MESSAGE("この環境では、読み取り専用のファイルにも書ける");
		} else {
			CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_ACCESS_DENIED);
			CHECK(Has(path, FILE_ATTRIBUTE_READONLY));
		}
		SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
	}
	SUBCASE("ほかのソフトが、書き込みを断って開いている") {
		const HANDLE other = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		REQUIRE(other != INVALID_HANDLE_VALUE);
		CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SHARING_VIOLATION);
		CloseHandle(other);
	}
	SUBCASE("フォルダーがない") {
		CHECK(f.document.Save((folder / L"ない" / L"a.txt").wstring(), f.document.Format()).error == ERROR_PATH_NOT_FOUND);
	}
	CHECK(ReadBytes(path) == bytes);
	CHECK(CountFiles(folder) == 1);
	CHECK(f.document.Modified());
	CHECK(f.document.Path() == path.wstring());
	CHECK(f.Text() == "changed original\r\n");

	// 妨げるものがなくなれば、保存できる
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(ReadBytes(path) == "changed original\r\n");
}

TEST_CASE("入れ替えられないファイルは、控えを取って直接書き換える") {
	const auto folder = NewFolder(L"direct");
	const auto temporary = NewFolder(L"temporary");
	const auto path = folder / L"a.txt";
	const std::string bytes = "original\r\n";
	WriteBytes(path, bytes);
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);

	// 削除や改名を断って開いているソフトがあると、入れ替えられない
	const HANDLE other = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	REQUIRE(other != INVALID_HANDLE_VALUE);

	SUBCASE("書ける") {
		f.Insert("changed ");
		// 消す権利のないフォルダーでは、作ったものを片付けられない
		const HANDLE created = FindFirstChangeNotificationW(folder.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME);
		REQUIRE(created != INVALID_HANDLE_VALUE);
		CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
		CHECK(WaitForSingleObject(created, 100) == WAIT_TIMEOUT);
		FindCloseChangeNotification(created);
		CHECK(ReadBytes(path) == "changed original\r\n");
		f.document.Send(SCI_CLEARALL);
		CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
		CHECK(ReadBytes(path).empty());
		CHECK(CountFiles(temporary) == 0);
	}
	SUBCASE("途中で失敗しても、元の内容に戻るか、控えが残る") {
		const std::string large = Repeat("0123456789abcde\n", 200 * 1024);	// 約3MB
		f.Insert(large);
		SUBCASE("元の内容が短ければ、戻せる") {
		}
		SUBCASE("元の内容も断られる所まであれば、控えが残る") {
			WriteBytes(path, large);
		}
		const std::string before = ReadBytes(path);
		// 2MB目から先だけ、書き込みを断る
		OVERLAPPED at = {};
		at.Offset = 2 * 1024 * 1024;
		REQUIRE(LockFileEx(other, LOCKFILE_FAIL_IMMEDIATELY, 0, 1024, 0, &at));
		const Document::Saved saved = f.document.Save(path.wstring(), f.document.Format());
		if (OnWine()) {
			MESSAGE("Wineは、ほかのソフトが断った範囲にも書けるので、途中の失敗を確かめられない");
		} else {
			CHECK(saved.error == ERROR_LOCK_VIOLATION);
			CHECK(f.document.Modified());
			if (before == bytes) {
				CHECK(ReadBytes(path) == bytes);
				CHECK(saved.backup.empty());
				CHECK(CountFiles(temporary) == 0);
			} else {
				REQUIRE_FALSE(saved.backup.empty());
				CHECK(ReadBytes(saved.backup) == before);
			}
		}
		UnlockFileEx(other, 0, 1024, 0, &at);
	}
	CloseHandle(other);
	CHECK(CountFiles(folder) == 1);
	std::filesystem::remove_all(temporary);
}

TEST_CASE("書けないフォルダーのファイルも、直接書き換えて保存できる") {
	const auto folder = NewFolder(L"locked");
	const auto temporary = NewFolder(L"temporary");
	const auto path = folder / L"a.txt";
	WriteBytes(path, "original");
	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	f.Insert("changed ");

	PSECURITY_DESCRIPTOR descriptor = nullptr;
	PACL before = nullptr;
	REQUIRE(GetNamedSecurityInfoW(folder.wstring().data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &before, nullptr, &descriptor) == ERROR_SUCCESS);
	EXPLICIT_ACCESSW deny = {};
	deny.grfAccessPermissions = FILE_ADD_FILE;
	deny.grfAccessMode = DENY_ACCESS;
	deny.grfInheritance = NO_INHERITANCE;
	deny.Trustee.TrusteeForm = TRUSTEE_IS_NAME;
	deny.Trustee.ptstrName = const_cast<wchar_t *>(L"CURRENT_USER");
	PACL after = nullptr;
	REQUIRE(SetEntriesInAclW(1, &deny, before, &after) == ERROR_SUCCESS);
	REQUIRE(SetNamedSecurityInfoW(folder.wstring().data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, after, nullptr) == ERROR_SUCCESS);

	const bool writable = CanOpen(folder / L"extra.txt", CREATE_NEW);
	if (writable) {
		std::filesystem::remove(folder / L"extra.txt");
		MESSAGE("この環境では、書けないフォルダーを作れない");
	}
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(ReadBytes(path) == "changed original");
	CHECK(CountFiles(folder) == 1);
	CHECK(CountFiles(temporary) == 0);
	if (!writable) {
		CHECK(f.document.Save((folder / L"b.txt").wstring(), f.document.Format()).error == ERROR_ACCESS_DENIED);
		CHECK(f.document.Path() == path.wstring());
	}

	SetNamedSecurityInfoW(folder.wstring().data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, before, nullptr);
	LocalFree(after);
	LocalFree(descriptor);
}

TEST_CASE("消す権利のないフォルダーに、本文の写しを残さない") {
	const auto folder = NewFolder(L"no delete");
	const auto temporary = NewFolder(L"temporary");
	const auto path = folder / L"a.txt";
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	// DT（FILE_DELETE_CHILD）は、フォルダーの中のものを消す権利。SD（DELETE）は自分を消す権利で、中に作るファイルだけに引き継ぐ
	REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(D;;DT;;;WD)(D;OIIO;SD;;;WD)(A;OICI;FA;;;WD)", SDDL_REVISION_1, &descriptor, nullptr));
	REQUIRE(SetFileSecurityW(folder.c_str(), DACL_SECURITY_INFORMATION, descriptor));
	LocalFree(descriptor);
	WriteBytes(path, "original");
	const HANDLE file = CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (file != INVALID_HANDLE_VALUE) {
		CloseHandle(file);
		MESSAGE("この環境では、消せないファイルを作れない");
	} else {
		Fixture f;
		REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
		f.Insert("changed ");
		CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
		CHECK(ReadBytes(path) == "changed original");
		CHECK(CountFiles(folder) == 1);
		CHECK(CountFiles(temporary) == 0);
	}
	for (const auto &each : { folder, path }) {
		REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;OICI;FA;;;WD)", SDDL_REVISION_1, &descriptor, nullptr));
		SetFileSecurityW(each.c_str(), DACL_SECURITY_INFORMATION, descriptor);
		LocalFree(descriptor);
	}
}

TEST_CASE("保存しても、アクセス権、作成日時、属性が変わらない") {
	const auto path = NewFolder(L"identity") / L"a.txt";
	WriteBytes(path, "original");
	const auto access = [&] {
		PSECURITY_DESCRIPTOR descriptor = nullptr;
		wchar_t *text = nullptr;	// 先頭の印は同じ意味でも変わるので、中身だけを比べる
		REQUIRE(GetNamedSecurityInfoW(path.wstring().data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr, &descriptor) == ERROR_SUCCESS);
		REQUIRE(ConvertSecurityDescriptorToStringSecurityDescriptorW(descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr));
		const std::wstring result = std::wcschr(text, L'(');
		LocalFree(text);
		LocalFree(descriptor);
		return result;
	};
	const auto created = [&] {
		WIN32_FILE_ATTRIBUTE_DATA data = {};
		REQUIRE(GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data));
		return static_cast<ULONGLONG>(data.ftCreationTime.dwHighDateTime) << 32 | data.ftCreationTime.dwLowDateTime;
	};

	// 継承を断ち、フォルダーと違うアクセス権にする
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)(A;;FA;;;BA)(A;;FR;;;WD)", SDDL_REVISION_1, &descriptor, nullptr));
	REQUIRE(SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, descriptor));
	LocalFree(descriptor);
	SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_HIDDEN);
	const std::wstring accessBefore = access();
	{
		const HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		const FILETIME old = { 0, 0x01C00000 };		// 2000年ごろ
		SetFileTime(file, &old, nullptr, nullptr);
		CloseHandle(file);
	}
	const ULONGLONG createdBefore = created();

	Fixture f;
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	f.Insert("changed ");
	CHECK(f.document.Save(path.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(ReadBytes(path) == "changed original");
	if (OnWine()) {
		MESSAGE("Wineには、作成日時やアクセス権を引き継ぐ機能がない");
		return;
	}
	CHECK(createdBefore == 0x01C0000000000000ULL);
	CHECK(created() == createdBefore);
	CHECK(access() == accessBefore);
	CHECK(Has(path, FILE_ATTRIBUTE_HIDDEN));
}

TEST_CASE("リンクは、リンク先を書き換える") {
	const auto folder = NewFolder(L"link");
	const auto other = NewFolder(L"link target");
	const auto target = other / L"target.txt";
	const auto link = folder / L"link.txt";
	WriteBytes(target, "original");
	if (!CreateSymbolicLinkW(link.c_str(), target.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)
			|| !Has(link, FILE_ATTRIBUTE_REPARSE_POINT)) {
		MESSAGE("この環境では、リンクを作れない");
		return;
	}
	Fixture f;
	REQUIRE(f.document.Open(link.wstring()) == ERROR_SUCCESS);
	f.Insert("changed ");
	CHECK(f.document.Save(link.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(f.document.Path() == link.wstring());
	CHECK(Has(link, FILE_ATTRIBUTE_REPARSE_POINT));
	CHECK_FALSE(Has(target, FILE_ATTRIBUTE_REPARSE_POINT));
	CHECK(ReadBytes(target) == "changed original");
	CHECK(CountFiles(folder) == 1);
	CHECK(CountFiles(other) == 1);
	CHECK(f.document.IsFile(target.wstring(), Document::RealPath(target.wstring())));

	// リンク先がまだないときは、リンク先に作る
	std::filesystem::remove(target);
	CHECK(f.document.Save(link.wstring(), f.document.Format()).error == ERROR_SUCCESS);
	CHECK(Has(link, FILE_ATTRIBUTE_REPARSE_POINT));
	CHECK(ReadBytes(target) == "changed original");
}

TEST_CASE("同じファイルを見分ける") {
	const auto folder = NewFolder(L"same file");
	const auto path = folder / L"Long file name.txt";
	WriteBytes(path, "a");
	WriteBytes(folder / L"other.txt", "a");
	Fixture f;
	const auto same = [&](const std::wstring &other) { return f.document.IsFile(other, Document::RealPath(other)); };
	CHECK_FALSE(same(path.wstring()));
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	CHECK(same(path.wstring()));
	CHECK(same((folder / L"LONG FILE NAME.TXT").wstring()));
	CHECK(same((folder / L".." / L"same file" / L"Long file name.txt").wstring()));
	wchar_t shorter[MAX_PATH];
	REQUIRE(GetShortPathNameW(path.c_str(), shorter, MAX_PATH));
	CHECK(same(shorter));
	CHECK_FALSE(same((folder / L"other.txt").wstring()));
	CHECK_FALSE(same((folder / L"ない.txt").wstring()));

	// 比べるときは、開いているファイルに触らない
	const std::wstring real = Document::RealPath(shorter);
	std::filesystem::remove(path);
	CHECK(f.document.IsFile(shorter, real));

	// 別の場所に保存したら、そちらと比べる
	const auto moved = folder / L"Another long name.txt";
	REQUIRE(f.document.Save(moved.wstring(), f.document.Format()).Ok());
	REQUIRE(GetShortPathNameW(moved.c_str(), shorter, MAX_PATH));
	CHECK(same(shorter));
	CHECK_FALSE(f.document.IsFile(path.wstring(), real));

	Fixture named;
	named.document.SetPath((folder / L"まだない.txt").wstring());
	CHECK(named.document.IsFile((folder / L"まだない.TXT").wstring(), {}));
	CHECK_FALSE(named.document.IsFile((folder / L"ない.txt").wstring(), {}));
}

TEST_CASE("使わないキーは、本文を変えない") {
	Fixture f;
	f.Insert("abc Def\r\nghi jkl\r\n");
	f.document.Send(SCI_EMPTYUNDOBUFFER);
	const std::string text = f.Text();
	const LRESULT zoom = f.document.Send(SCI_GETZOOM);
	for (int key = 'A'; key <= 'Z'; key++) {
		for (const bool shift : { false, true }) {
			if (std::strchr(shift ? "E" : "ACEIVXYZ", key)) {
				continue;
			}
			f.document.Send(SCI_SETSEL, 1, 2);
			f.Press(key, true, shift);
			CAPTURE(static_cast<char>(key));
			CAPTURE(shift);
			CHECK(f.Text() == text);
			CHECK(f.document.Send(SCI_GETSELECTIONSTART) == 1);
			CHECK(f.document.Send(SCI_GETSELECTIONEND) == 2);
		}
	}
	for (const int key : { VK_ADD, VK_SUBTRACT, VK_DIVIDE }) {
		f.Press(key, true);
	}
	CHECK(f.document.Send(SCI_GETZOOM) == zoom);
	// 目に見えない制御文字と、種類の違う改行を入れない
	f.Press(VK_RETURN, true);
	for (const char ch : { '\x1B', '\x1C', '\x1D', '\x1E', '\x1F', '\x7F' }) {
		f.Type(ch);
	}
	CHECK(f.Text() == text);

	// 使うキー
	f.document.Send(SCI_SETSEL, 0, 3);
	f.Press('X', true);
	CHECK(f.Text() == " Def\r\nghi jkl\r\n");
	f.Press('Z', true);
	CHECK(f.Text() == text);
	f.Press('Y', true);
	CHECK(f.Text() == " Def\r\nghi jkl\r\n");
	f.Press('Z', true);
	f.Press('Z', true, true);
	CHECK(f.Text() == " Def\r\nghi jkl\r\n");
	f.Press('V', true);
	CHECK(f.Text() == text);
	f.Press('A', true);
	CHECK(f.document.Send(SCI_GETSELECTIONEND) == static_cast<LRESULT>(text.size()));
	f.Press(VK_TAB);
	CHECK(f.Text() == "\tabc Def\r\n\tghi jkl\r\n");
	f.Press(VK_TAB, false, true);
	CHECK(f.Text() == text);
}

TEST_CASE("改行すると、前の行の字下げを引き継ぎ、1回で元に戻せる") {
	Fixture f;
	const std::string line = "\t 　・議題";
	f.Insert(line);
	f.Press(VK_RETURN);
	CHECK(f.Text() == line + "\r\n\t 　");
	CHECK(f.document.Line() == 2);
	CHECK(f.document.Column() == 8);
	f.Press('Z', true);
	CHECK(f.Text() == line);
	f.Press('Y', true);
	CHECK(f.Text() == line + "\r\n\t 　");
	f.Press('Z', true);

	// 選んだ文字を改行に置き換えたときも、1回で戻る
	f.document.Send(SCI_SETSEL, static_cast<WPARAM>(std::strlen("\t 　・")), static_cast<LPARAM>(line.size()));
	f.Press(VK_RETURN);
	CHECK(f.Text() == "\t 　・\r\n\t 　");
	f.Press('Z', true);
	CHECK(f.Text() == line);

	// 字下げの途中で改行しても、増えない
	f.document.Send(SCI_GOTOPOS, 1);
	f.Press(VK_RETURN);
	CHECK(f.Text() == "\t\r\n\t 　・議題");

	const auto path = NewFolder(L"indent") / L"indent.txt";
	for (const char *const eol : { "\n", "\r" }) {
		WriteBytes(path, std::string("  a") + eol);
		REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
		f.document.Send(SCI_GOTOPOS, 3);
		f.Press(VK_RETURN);
		CHECK(f.Text() == std::string("  a") + eol + "  " + eol);
	}
}

TEST_CASE("TabとShift+Tabは、行頭の1段だけを足し引きし、もとの空白を変えない") {
	Fixture f;
	const std::string text = "a:\n  b: 1\n    c: 2\n\n \t d: 3\n\t    e\n     f";
	const auto start = [&] { return f.document.Send(SCI_GETSELECTIONSTART); };
	const auto end = [&] { return f.document.Send(SCI_GETSELECTIONEND); };
	f.Insert(text);

	SUBCASE("選んだ行。空の行には足さない") {
		f.Press('A', true);
		f.Press(VK_TAB);
		CHECK(f.Text() == "\ta:\n\t  b: 1\n\t    c: 2\n\n\t \t d: 3\n\t\t    e\n\t     f");
		f.Press(VK_TAB, false, true);
		CHECK(f.Text() == text);
		f.Press(VK_TAB, false, true);
		CHECK(f.Text() == "a:\nb: 1\nc: 2\n\n\t d: 3\n    e\n f");
		f.Press('Z', true);
		CHECK(f.Text() == text);
	}
	SUBCASE("選んだ所が行の先頭で終わっていれば、その行は変えない。続けて押せる") {
		f.document.Send(SCI_SETSEL, 4, 19);		// 2行目の途中から、4行目の先頭まで
		for (int i = 0; i < 2; i++) {
			f.Press(VK_TAB);
		}
		CHECK(f.Text().substr(0, 25) == "a:\n\t\t  b: 1\n\t\t    c: 2\n\n ");
		CHECK(start() == 3);
		CHECK(end() == 23);
		f.Press('Z', true);
		CHECK(f.Text().substr(0, 23) == "a:\n\t  b: 1\n\t    c: 2\n\n ");
	}
	SUBCASE("1行の中では、カーソルの所にタブを入れ、Shift+Tabでその行を戻す") {
		f.document.Send(SCI_GOTOPOS, 14);		// 「c: 2」の前
		f.Press(VK_TAB);
		CHECK(f.Text().substr(10, 9) == "    \tc: 2");
		f.document.Send(SCI_SETSEL, 16, 17);
		f.Press(VK_TAB);
		CHECK(f.Text().substr(10, 9) == "    \tc\t 2");
		CHECK(start() == 17);
		CHECK(end() == 17);
		f.Press(VK_TAB, false, true);
		CHECK(f.Text().substr(10, 5) == "\tc\t 2");
		CHECK(start() == 13);
		CHECK(end() == 13);
	}
	SUBCASE("矩形選択では、どの行にも入れる") {
		f.document.Send(SCI_SETRECTANGULARSELECTIONANCHOR, 3);
		f.document.Send(SCI_SETRECTANGULARSELECTIONCARET, 10);
		f.Press(VK_TAB);
		CHECK(f.Text().substr(0, 22) == "a:\n\t  b: 1\n\t    c: 2\n\n");
		f.Press(VK_TAB, false, true);
		CHECK(f.Text() == text);
	}
}

TEST_CASE("HomeとEndは、折り返した行の端で止まり、もう一度押すと段落の端へ動く") {
	Fixture f;
	f.Insert(Repeat("まず現状の課題を共有し、対応方針を相談する。", 8));
	const LRESULT length = f.document.Send(SCI_GETLENGTH);
	const auto at = [&] { return f.document.Send(SCI_GETCURRENTPOS); };
	const auto row = [&] { return f.document.Send(SCI_POINTYFROMPOSITION, 0, at()); };
	f.document.Place({ 0, 0, 300, 400 });
	REQUIRE(f.document.Send(SCI_WRAPCOUNT, 0) > 3);
	f.document.Send(SCI_GOTOPOS, length / 2 / 3 * 3);
	const LRESULT middle = row();
	f.Press(VK_END);
	CHECK(row() == middle);
	const LRESULT right = at();
	CHECK(right > length / 2);
	f.Press(VK_HOME, false, true);
	CHECK(row() == middle);
	CHECK(f.document.Send(SCI_GETSELECTIONEND) == right);
	CHECK(at() > 0);
	f.Press(VK_HOME);
	CHECK(at() == 0);
	f.document.Send(SCI_GOTOPOS, right);
	f.Press(VK_END);
	CHECK(at() == length);

	f.document.SetView({ 100, false, true });
	f.document.Send(SCI_GOTOPOS, right);
	f.Press(VK_HOME);
	CHECK(at() == 0);
	f.Press(VK_END, false, true);
	CHECK(f.document.Send(SCI_GETSELECTIONSTART) == 0);
	CHECK(at() == length);
}

TEST_CASE("貼り付けた文字の改行が、ファイルの改行にそろう") {
	const auto path = NewFolder(L"paste") / L"paste.txt";
	SetClipboard(L"x\r\ny\nz\rw");
	for (const char *const eol : { "\r\n", "\n", "\r" }) {
		WriteBytes(path, std::string("a") + eol);
		Fixture f;
		REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
		f.Press('V', true);
		CHECK(f.Text() == std::string("x") + eol + "y" + eol + "z" + eol + "wa" + eol);
	}
}

TEST_CASE("矩形選択に、まとめて入力できる") {
	Fixture f;
	if (NoFont(f.document)) {
		return;
	}
	f.Insert("abc\r\ndef\r\nghi");
	f.document.GoToLine(1);
	f.Press(VK_RIGHT);
	f.Press(VK_DOWN, false, true, true);
	f.Press(VK_DOWN, false, true, true);
	CHECK(f.document.Send(SCI_GETSELECTIONS) == 3);
	f.Type('-');
	CHECK(f.Text() == "a-bc\r\nd-ef\r\ng-hi");

	// Alt＋ドラッグ
	const auto point = [&](LRESULT position) {
		return MAKELPARAM(f.document.Send(SCI_POINTXFROMPOSITION, 0, position), f.document.Send(SCI_POINTYFROMPOSITION, 0, position) + 5);
	};
	BYTE before[256] = {};
	GetKeyboardState(before);
	BYTE state[256] = {};
	state[VK_MENU] = 0x80;
	SetKeyboardState(state);
	SendMessageW(f.document.Window(), WM_LBUTTONDOWN, MK_LBUTTON, point(1));
	SendMessageW(f.document.Window(), WM_MOUSEMOVE, MK_LBUTTON, point(14));
	SendMessageW(f.document.Window(), WM_LBUTTONUP, 0, point(14));
	SetKeyboardState(before);
	CHECK(f.document.Send(SCI_SELECTIONISRECTANGLE));
	CHECK(f.document.Send(SCI_GETSELECTIONS) == 3);
	f.Press(VK_DELETE);
	CHECK(f.Text() == "abc\r\ndef\r\nghi");
}

TEST_CASE("大きい本文でも、待たされない") {
	if (OnWine()) {
		MESSAGE("WineのDirectWriteは何十倍も遅く、速さを確かめられない");
		return;
	}
	const std::wstring item = L"{\"id\":12345,\"name\":\"山田 太郎\",\"date\":\"2024/04/01\"},";
	std::wstring json;
	while (json.size() < 1000 * 1000) {
		json += item;
	}
	SetClipboard(json);
	const auto measure = [](const std::string &name, const Fixture &f, auto &&action) {
		ShowWindow(f.parent.hwnd, SW_SHOWNOACTIVATE);
		UpdateWindow(f.document.Window());
		const auto start = std::chrono::steady_clock::now();
		action();
		UpdateWindow(f.document.Window());
		const auto taken = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		MESSAGE(name << "：" << taken << "ミリ秒");
		CHECK(taken < 1000);		// 遅い環境でも超えない、ゆるい上限
	};
	Fixture f;
	measure("貼り付け", f, [&] { f.Press('V', true); });
	measure("1文字の入力", f, [&] { f.Type('a'); });
	measure("幅の変更", f, [&] { f.document.Place({ 0, 0, 300, 400 }); });
	CHECK(f.document.Send(SCI_GETLENGTH) > 1000 * 1000);

	const auto change = [&](const std::string &name, const std::string &text) {
		Fixture g;
		g.Insert(text);
		measure(name + "の幅の変更", g, [&] { g.document.Place({ 0, 0, 300, 400 }); });
		measure(name + "の文字サイズの変更", g, [&] { g.document.SetView({ 130, true, true }); });
	};
	change("5万字の原稿", Paragraphs(550));
	std::string log;
	for (unsigned i = 1; log.size() < 900 * 1024; i++) {	// 同じ行を繰り返すと、計算の結果が使い回される
		log += std::to_string(i * 2654435761u) + " [INFO] request " + std::to_string(i * 40503u) + " from session " + std::to_string(i * 2246822519u) + " finished in " + std::to_string(i % 977) + " ms\n";
	}
	change("900KBのログ", log);
}

TEST_CASE("幅、文字サイズ、折り返しを変えても、読んでいた所を見失わない") {
	Fixture f;
	f.Insert(Paragraphs(230));
	const auto top = [&] { return f.document.Send(SCI_DOCLINEFROMVISIBLE, f.document.Send(SCI_GETFIRSTVISIBLELINE)); };
	const auto row = [&] { return f.document.Send(SCI_GETFIRSTVISIBLELINE) - f.document.Send(SCI_VISIBLEFROMDOCLINE, top()); };
	f.document.Place({ 0, 0, 300, 400 });
	REQUIRE(f.document.Send(SCI_WRAPCOUNT, 201) > 4);
	f.document.Send(SCI_SETFIRSTVISIBLELINE, f.document.Send(SCI_VISIBLEFROMDOCLINE, 201) + 2);
	REQUIRE(top() == 201);
	REQUIRE(row() == 2);

	for (int width = 310; width <= 700; width += 7) {
		f.document.Place({ 0, 0, width, 400 });
		CAPTURE(width);
		CHECK(top() == 201);
	}
	f.document.Place({ 0, 0, 300, 400 });
	CHECK(top() == 201);
	CHECK(row() == 2);

	const LRESULT before = f.document.Send(SCI_TEXTHEIGHT, 0);
	for (const int size : { 50, 130, 250, 400 }) {
		f.document.SetView({ size, true, true });
		CAPTURE(size);
		CHECK(top() == 201);
	}
	f.document.SetView({ 100, true, true });
	CHECK(f.document.Send(SCI_TEXTHEIGHT, 0) == before);
	CHECK(top() == 201);
	CHECK(row() == 2);

	f.document.SetView({ 100, false, true });
	CHECK(f.document.Send(SCI_WRAPCOUNT, 201) == 1);
	CHECK(f.document.Send(SCI_GETFIRSTVISIBLELINE) == 201);
	f.document.SetView({ 100, true, false });
	CHECK(f.document.Send(SCI_GETMARGINWIDTHN, 1) == 0);
	CHECK(top() == 201);

	// 拡大率が変わった知らせ。文字と余白を計算し直しても、同じ所
	SendMessageW(f.document.Window(), WM_DPICHANGED_AFTERPARENT, 0, 0);
	CHECK(top() == 201);
	CHECK(f.document.Send(SCI_TEXTHEIGHT, 0) == before);

	// 隠して出し直しても、同じ所
	f.document.SetView({ 100, true, true });
	const LRESULT first = f.document.Send(SCI_GETFIRSTVISIBLELINE);
	f.document.Place({});
	CHECK_FALSE(HasStyle(f.document.Window(), WS_VISIBLE));
	f.document.Place({ 0, 0, 300, 400 });
	CHECK(HasStyle(f.document.Window(), WS_VISIBLE));
	CHECK(f.document.Send(SCI_GETFIRSTVISIBLELINE) == first);
}

TEST_CASE("折り返さないとき、文字サイズを変えても、見ている列を見失わない") {
	Fixture f;
	std::string line;
	for (int i = 0; i < 60; i++) {
		line += "column" + std::to_string(i) + ",";
	}
	f.Insert(Repeat(line + "\n", 30));
	ShowWindow(f.parent.hwnd, SW_SHOWNOACTIVATE);
	const auto settle = [&] {		// 描いた後に、横スクロールの長さが決まる
		UpdateWindow(f.document.Window());
		MSG message;
		for (const ULONGLONG end = GetTickCount64() + 200; GetTickCount64() < end; Sleep(10)) {
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
				DispatchMessageW(&message);
			}
		}
	};
	f.document.SetView({ 100, false, true });
	f.document.GoToLine(3);
	f.Press(VK_END);
	settle();
	const auto offset = [&] { return f.document.Send(SCI_GETXOFFSET); };
	const LRESULT before = offset();
	REQUIRE(before > 500);
	for (const int size : { 110, 200, 50, 100 }) {
		CAPTURE(size);
		f.document.SetView({ size, false, true });
		CHECK(offset() == doctest::Approx(static_cast<double>(before * size / 100)).epsilon(0.02));
		settle();
		CHECK(offset() == doctest::Approx(static_cast<double>(before * size / 100)).epsilon(0.02));
	}
	f.document.SetView({ 100, false, false });
	CHECK(offset() == doctest::Approx(static_cast<double>(before)).epsilon(0.02));
	f.document.SetView({ 100, true, true });
	CHECK(offset() == 0);
}

TEST_CASE("長い本文でも、上端の行を保つ") {
	const auto path = NewFolder(L"top") / L"top.txt";
	for (const int paragraphs : { 600, 6000 }) {		// 計算を待つものと、1MBを超えて待たないもの
		CAPTURE(paragraphs);
		if (paragraphs > 600 && OnWine()) {
			MESSAGE("WineのDirectWriteは何十倍も遅く、長い本文では時間がかかりすぎる");
			continue;
		}
		WriteBytes(path, Paragraphs(paragraphs));
		Fixture f;
		REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
		REQUIRE((f.document.Send(SCI_GETLENGTH) > 1024 * 1024) == (paragraphs == 6000));
		const LRESULT line = paragraphs * 2 / 3;
		const auto top = [&] { return f.document.Send(SCI_DOCLINEFROMVISIBLE, f.document.Send(SCI_GETFIRSTVISIBLELINE)); };
		const auto settle = [&] { f.document.Send(SCI_ENSUREVISIBLE, f.document.Send(SCI_GETLINECOUNT) - 1); };	// 後から進む計算を、終わらせる
		f.document.Send(SCI_SETFIRSTVISIBLELINE, f.document.Send(SCI_VISIBLEFROMDOCLINE, line));
		REQUIRE(top() == line);
		f.document.Place({ 0, 0, 300, 400 });
		CHECK(top() == line);
		f.document.Place({ 0, 0, 350, 400 });	// 計算が終わらないうちに、続けて変える
		CHECK(top() == line);
		settle();
		CHECK(top() == line);
		for (const View &view : { View{ 200, true, true }, View{ 200, false, true }, View{ 100, true, true } }) {
			f.document.SetView(view);
			CHECK(top() == line);
			settle();
			CHECK(top() == line);
		}
	}
}

TEST_CASE("行の高さと左の余白") {
	Fixture f;
	const int dpi = static_cast<int>(GetDpiForWindow(f.document.Window()));
	for (const int size : { 50, 100, 130, 400 }) {
		f.document.SetView({ size, true, true });
		CAPTURE(size);
		CHECK(f.document.Send(SCI_STYLEGETSIZEFRACTIONAL, STYLE_DEFAULT) == 11 * size);
		CHECK(f.document.Send(SCI_TEXTHEIGHT, 0) == doctest::Approx(11.0 * size / 100 * dpi / 72 * 1.6).epsilon(0.05));
	}
	f.document.SetView({ 100, true, true });
	CHECK(f.document.Send(SCI_GETMARGINWIDTHN, 0) == Scale(f.document.Window(), 12));
	if (NoFont(f.document)) {
		return;
	}
	const LRESULT narrow = f.document.Send(SCI_GETMARGINWIDTHN, 1);
	f.Insert(Repeat("\r\n", 998));
	CHECK(f.document.Send(SCI_GETMARGINWIDTHN, 1) == narrow);
	f.Insert(Repeat("\r\n", 1));
	CHECK(f.document.Send(SCI_GETMARGINWIDTHN, 1) > narrow);
	f.Press(VK_BACK);
	CHECK(f.document.Send(SCI_GETMARGINWIDTHN, 1) == narrow);
}

TEST_CASE("行と桁、移動") {
	Fixture f;
	f.Insert(Paragraphs(2000));
	CHECK(f.document.Line() == 2001);
	f.document.GoToLine(1000);
	CHECK(f.document.Line() == 1000);
	CHECK(f.document.Column() == 1);
	const auto caretVisible = [&] {
		const LRESULT position = f.document.Send(SCI_GETCURRENTPOS);
		const LRESULT y = f.document.Send(SCI_POINTYFROMPOSITION, 0, position);
		return y >= 0 && y + f.document.Send(SCI_TEXTHEIGHT, 0) <= 400;
	};
	CHECK(caretVisible());
	f.document.GoToLine(0);
	CHECK(f.document.Line() == 1);
	f.document.GoToLine(99999);
	CHECK(f.document.Line() == 2001);
	CHECK(caretVisible());

	Fixture g;
	g.Insert("aあ\tb");
	CHECK(g.document.Line() == 1);
	CHECK(g.document.Column() == 6);

	// 開いた直後で、折り返しの計算が済んでいないとき
	const auto path = NewFolder(L"goto") / L"goto.txt";
	WriteBytes(path, Paragraphs(6000));
	const auto settle = [&] { f.document.Send(SCI_ENSUREVISIBLE, f.document.Send(SCI_GETLINECOUNT) - 1); };	// 後から進む計算を、終わらせる
	for (const int line : { 5000, 6001 }) {
		REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
		f.document.GoToLine(line);
		CHECK(caretVisible());
		settle();
		CHECK(f.document.Line() == line);
		CHECK(caretVisible());
	}

	// 長い行の途中
	WriteBytes(path, Paragraphs(100) + Repeat("0123456789", 120 * 1024) + "\r\n" + Paragraphs(100));
	REQUIRE(f.document.Open(path.wstring()) == ERROR_SUCCESS);
	f.document.GoTo(Paragraphs(100).size() + 600 * 1024);
	CHECK(f.document.Line() == 101);
	CHECK(caretVisible());
	settle();
	CHECK(caretVisible());
}

TEST_CASE("本体への知らせ") {
	Parent parent;
	auto document = std::make_unique<Document>(parent.hwnd);
	parent.document = document.get();
	const HWND hwnd = document->Window();
	REQUIRE(hwnd);
	CHECK_FALSE(HasStyle(hwnd, WS_VISIBLE));
	CHECK(HasStyle(hwnd, WS_CLIPSIBLINGS));

	// ファイルのドロップは、自分では受け取らず、本体に任せる
	CHECK(GetPropW(hwnd, L"OleDropTargetInterface") == nullptr);

	// Ctrl＋ホイールは、本体が受け取る。本文は拡大も移動もしない
	SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, WHEEL_DELTA), 0);
	SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL | MK_SHIFT, WHEEL_DELTA), 0);
	CHECK(parent.wheels == 2);
	CHECK(document->Send(SCI_GETZOOM) == 0);
	SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
	CHECK(parent.wheels == 2);

	// 未保存の印
	parent.refreshes = 0;
	SendMessageW(hwnd, WM_CHAR, L'a', 1);
	CHECK(parent.refreshes > 0);
	CHECK_FALSE(document->Overtype());
	document->Send(SCI_EDITTOGGLEOVERTYPE);
	CHECK(document->Overtype());
	CHECK(parent.commands == 0);

	// 本体と一緒に消えても、残った Document を安全に片付けられる
	DestroyWindow(parent.hwnd);
	parent.hwnd = nullptr;
	CHECK(document->Window() == nullptr);
	CHECK(document->Send(SCI_GETLENGTH) == 0);
	document.reset();
}

int main(int count, char **arguments) {
	SetConsoleOutputCP(CP_UTF8);
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	root = std::filesystem::temp_directory_path() / (L"document_test " + std::to_wstring(GetCurrentProcessId()));
	std::filesystem::create_directories(root / L"temporary");
	const std::wstring temporary = (root / L"temporary").wstring();
	SetEnvironmentVariableW(L"TMP", temporary.c_str());
	SetEnvironmentVariableW(L"TEMP", temporary.c_str());

	doctest::Context context(count, arguments);
	const int result = context.run();

	std::error_code ignored;
	std::filesystem::remove_all(root, ignored);
	Scintilla_ReleaseResources();
	OleUninitialize();
	return result;
}
