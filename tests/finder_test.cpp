// 本物の窓で、本文での検索と置換を確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#define DOCTEST_CONFIG_TREAT_CHAR_STAR_AS_STRING
#include <doctest/doctest.h>

#include "app/Finder.hpp"
#include "app/Paint.hpp"

#include <Scintilla.h>
#include <ole2.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <new>
#include <random>
#include <string>
#include <utility>
#include <vector>

using codec::Eol;
using codec::WithEol;
using search::Clock;
using search::Match;
using Moved = Finder::Moved;
using namespace std::chrono_literals;
using namespace std::string_literals;

// これ以上の大きさのメモリーを取れなくする
static size_t refusedSize = SIZE_MAX;
static int refusedTurn = 0;		// 0なら、いつも。1以上なら、数えて、その回だけ
static int turn = 0;

void *operator new(size_t size) {
	if (size < refusedSize || (refusedTurn > 0 && ++turn != refusedTurn)) {
		if (void *const memory = HeapAlloc(GetProcessHeap(), 0, size)) {
			return memory;
		}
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

// 本体の代わりに、知らせと時計を受け取る窓
class Parent {
public:
	Parent() {
		WNDCLASSW windowClass = {};
		windowClass.lpfnWndProc = Procedure;
		windowClass.hInstance = GetModuleHandleW(nullptr);
		windowClass.lpszClassName = L"FinderTestParent";
		RegisterClassW(&windowClass);
		hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, 0, 0, 800, 600, nullptr, nullptr, windowClass.hInstance, nullptr);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	}
	~Parent() {
		DestroyWindow(hwnd);
	}

	HWND hwnd = nullptr;
	std::vector<Document *> documents;
	Finder *finder = nullptr;
	int ticks = 0;

private:
	static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
		auto *const self = reinterpret_cast<Parent *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (self && message == WM_NOTIFY) {
			const auto &notification = *reinterpret_cast<const SCNotification *>(lParam);
			for (Document *const document : self->documents) {
				if (document->Window() == notification.nmhdr.hwndFrom) {
					document->Notify(notification);
				}
			}
			if (self->finder) {
				self->finder->Notify(notification);
			}
			return 0;
		}
		if (self && message == WM_TIMER && wParam == Finder::timer) {
			self->ticks++;
			if (self->finder) {
				self->finder->Tick();
			}
			return 0;
		}
		return DefWindowProcW(hwnd, message, wParam, lParam);
	}
};

void WriteBytes(const std::filesystem::path &path, const std::string &bytes) {
	std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string Repeat(const std::string &text, int count) {
	std::string out;
	for (int i = 0; i < count; i++) {
		out += text;
	}
	return out;
}

// 「1-3 5-5」の形にする
std::string Show(const std::vector<Match> &matches) {
	std::string out;
	for (const Match &match : matches) {
		out += (out.empty() ? "" : " ") + std::to_string(match.start) + "-" + std::to_string(match.end);
	}
	return out;
}

Finder::Query Regex(const std::string &text) {
	return { text, true, false, true };
}

struct Fixture {
	Parent parent;
	Document document{ parent.hwnd };
	Finder finder{ parent.hwnd };
	int changes = 0;		// onCount が呼ばれた回数

	explicit Fixture(Eol eol = Eol::CrLf) {
		REQUIRE(document.Window());
		parent.documents.push_back(&document);
		parent.finder = &finder;
		finder.onCount = [this] { changes++; };
		ShowWindow(parent.hwnd, SW_SHOWNOACTIVATE);
		document.Place({ 0, 0, 700, 500 });
		SetEol(eol);
		finder.Attach(&document, true);
	}

	void SetEol(Eol eol) {
		const auto path = root / L"改行.txt";
		WriteBytes(path, WithEol("あ\n", eol));
		REQUIRE(document.Open(path.wstring(), codec::Encoding::Utf8) == ERROR_SUCCESS);
		REQUIRE(document.Format().eol == eol);
	}
	size_t Ask(UINT message, size_t first = 0, size_t second = 0) const {
		return static_cast<size_t>(document.Send(message, first, static_cast<LPARAM>(second)));
	}
	std::string Text() const {
		return { reinterpret_cast<const char *>(document.Send(SCI_GETCHARACTERPOINTER)), Ask(SCI_GETLENGTH) };
	}
	// 開いた直後と同じ状態にする
	void SetText(const std::string &text) {
		document.Send(SCI_CLEARALL);
		document.Send(SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
		document.Send(SCI_EMPTYUNDOBUFFER);
		document.Send(SCI_SETSAVEPOINT);
		document.Send(SCI_SETSEL, 0, 0);
	}
	void Insert(size_t position, const std::string &text) {
		document.Send(SCI_INSERTTEXT, position, reinterpret_cast<LPARAM>(text.c_str()));
	}
	void Select(size_t anchor, size_t caret) {
		Ask(SCI_SETSEL, anchor, caret);
	}
	// 描く直前に届く知らせ。描くと遅いので、これだけを送る
	void Update() {
		SCNotification notification = {};
		notification.nmhdr.hwndFrom = document.Window();
		notification.nmhdr.code = SCN_UPDATEUI;
		finder.Notify(notification);
	}
	// カーソルを置く。今の一致と同じ所でも、置き直したことが伝わるようにする
	void Click(size_t position) {
		for (const size_t caret : { position > 0 ? 0 : Ask(SCI_GETLENGTH), position }) {
			Select(caret, caret);
			Update();
		}
	}
	Match Selection() const {
		return { Ask(SCI_GETSELECTIONSTART), Ask(SCI_GETSELECTIONEND) };
	}
	std::string Selected() const {
		return Show({ Selection() });
	}
	// 数え終わるまで進める。時計は待たない
	Finder::Count Settle() {
		finder.Tick();
		for (int i = 0; i < 100000 && !finder.Current().finished && finder.Current().total < Finder::countLimit && finder.Error().empty(); i++) {
			finder.Tick();
		}
		return finder.Current();
	}
	void Draw() const {
		RedrawWindow(document.Window(), nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
	}
	void Pump(DWORD milliseconds) const {
		const ULONGLONG end = GetTickCount64() + milliseconds;
		do {
			MSG message;
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
				DispatchMessageW(&message);
			}
			Sleep(2);
		} while (GetTickCount64() < end);
	}
	std::vector<Match> Painted(int indicator) const {
		std::vector<Match> found;
		const size_t length = Ask(SCI_GETLENGTH);
		for (size_t at = 0; at < length;) {
			const size_t end = Ask(SCI_INDICATOREND, static_cast<size_t>(indicator), at);
			if (end <= at) {
				break;
			}
			if (Ask(SCI_INDICATORVALUEAT, static_cast<size_t>(indicator), at)) {
				found.push_back({ at, end });
			}
			at = end;
		}
		return found;
	}
	std::string PaintedMatches() const {
		return Show(Painted(Document::matchIndicator));
	}
	std::string PaintedCurrent() const {
		return Show(Painted(Document::currentIndicator));
	}
};

// 数え上げの見本。1つずつ、先頭から順に調べる
std::vector<Match> Expected(const std::string &body, const Finder::Query &query, std::vector<Match> ranges = {}) {
	if (ranges.empty()) {
		ranges.push_back({ 0, body.size() });
	}
	std::vector<Match> found;
	if (!query.regex) {
		const auto lower = [](std::string text) {
			std::transform(text.begin(), text.end(), text.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
			return text;
		};
		const std::string text = query.matchCase ? body : lower(body);
		const std::string word = query.matchCase ? query.text : lower(query.text);
		for (const Match &range : ranges) {
			for (size_t at = text.find(word, range.start); at != std::string::npos && at + word.size() <= range.end; at = text.find(word, at + word.size())) {
				found.push_back({ at, at + word.size() });
			}
		}
		return found;
	}
	const search::Regex regex(query.text, query.matchCase, query.word);
	const search::Flat flat(body);
	for (const Match &range : ranges) {
		search::RegexWalker walker(regex, &flat, range);
		for (Match match; walker.Next(body, match, Clock::now() + 1min) == search::Walker::Step::Found;) {
			found.push_back(match);
		}
	}
	return found;
}

// 塗られた所が、見えている一致と合うか
void CheckPaint(const Fixture &f, const std::vector<Match> &matches) {
	const size_t top = f.Ask(SCI_GETFIRSTVISIBLELINE);
	const size_t rows = f.Ask(SCI_LINESONSCREEN);
	const auto position = [&](size_t row) { return f.Ask(SCI_POSITIONFROMLINE, std::min(f.Ask(SCI_DOCLINEFROMVISIBLE, row) + 1, f.Ask(SCI_GETLINECOUNT))); };
	const size_t start = f.Ask(SCI_POSITIONFROMLINE, f.Ask(SCI_DOCLINEFROMVISIBLE, top));
	const size_t end = position(top + rows - 1);
	const size_t limit = position(top + rows + 1);
	std::vector<Match> least;		// 必ず塗るもの
	std::vector<Match> most;		// 塗ってよいもの
	for (const Match &match : matches) {
		if (match.start < match.end) {
			for (const auto &[list, last] : { std::pair{ &least, end }, std::pair{ &most, limit } }) {
				if (match.end > start && match.start < last) {
					if (!list->empty() && list->back().end == match.start) {
						list->back().end = match.end;
					} else {
						list->push_back(match);
					}
				}
			}
		}
	}
	const std::vector<Match> painted = f.Painted(Document::matchIndicator);
	const auto covers = [](const std::vector<Match> &outer, const std::vector<Match> &inner) {
		return std::all_of(inner.begin(), inner.end(), [&](const Match &part) {
			return std::any_of(outer.begin(), outer.end(), [&](const Match &each) { return each.start <= part.start && part.end <= each.end; });
		});
	};
	CAPTURE(Show(painted));
	CAPTURE(Show(least));
	CAPTURE(Show(most));
	CHECK(covers(painted, least));
	CHECK(covers(most, painted));
}

// 掛かった時間。ミリ秒
template <typename Action>
double Taken(Action &&action) {
	const auto start = Clock::now();
	action();
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

bool OnWine() {
	return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
}

// 番号つきの行。1つおきに「対象」がある
std::string Lines(int count) {
	std::string text;
	for (int i = 1; i <= count; i++) {
		text += std::to_string(i) + (i % 2 ? " 対象の行\r\n" : " ほかの行\r\n");
	}
	return text;
}

struct Case {
	const char *source;
	const char *pattern;
	const char *replacement;
	const char *want;
	int count;
};

// 本文と期待は \n で書いておき、改行の種類に合わせる
constexpr Case cases[] = {
	{ "あ\n\nい\n\n\nう\n", R"(^\r\n)", "", "あ\nい\nう\n", 3 },
	{ "あ\nい\nう", R"(\r\n)", ",", "あ,い,う", 2 },
	{ "a,b,c\n,\n", ",", R"(\r\n)", "a\nb\nc\n\n\n", 3 },
	{ "2026/12/25 と 2027/01/02\n", R"((\d{4})/(\d\d)/(\d\d))", "$1-$2-$3", "2026-12-25 と 2027-01-02\n", 2 },
	{ "あ\n\nい\n", "^", "・", "・あ\n・\n・い\n", 3 },
	{ "あ  \nい\t\n　\n\nう", R"(\s+$)", "", "あ\nい\n\n\nう", 3 },
	{ "a,b,c\nなし\nc,d\n", "^[^,]*,", "", "b,c\nなし\nd\n", 2 },
	{ "a,b\nc,d", "[^,]+", R"("$0")", "\"a\",\"b\"\n\"c\",\"d\"", 4 },
	// 表の例のほかに、間違えやすいもの
	{ "あ\n\nい\n", "$", "。", "あ。\n。\nい。\n", 3 },
	{ "ab\n", "x*", "-", "-a-b-\n", 3 },
	{ "aaaaa\n", "aa", "a", "aaa\n", 2 },
	{ "あ\n\n\n\nい", R"(\n{3,})", R"(\n\n)", "あ\n\nい", 1 },
	{ "開始\n中\n終了\n", R"(開始\n.*\n終了)", "X", "X\n", 1 },
	{ "😀あ😀い\n", "(.)(.)", "$2$1", "あ😀い😀\n", 2 },
	{ "x1 y2\n", R"([a-z]\K\d)", "<$0>", "x<1> y<2>\n", 2 },
	{ "x\n", "x", R"(C:\Users\Desktop)", "C:\\Users\\Desktop\n", 1 },
	{ "ab\n", "^", "", "ab\n", 1 },
	{ "ab\n", "a", "$0", "ab\n", 1 },
};

}

TEST_CASE("例のとおりに、すべて置き換える。1回で元に戻る") {
	for (const Eol eol : { Eol::CrLf, Eol::Lf, Eol::Cr }) {
		Fixture f(eol);
		for (const Case &c : cases) {
			CAPTURE(static_cast<int>(eol));
			CAPTURE(c.pattern);
			CAPTURE(c.source);
			const std::string source = WithEol(c.source, eol);
			f.SetText(source);
			f.finder.SetQuery(Regex(c.pattern));
			CHECK(f.Settle() == Finder::Count{ 0, static_cast<size_t>(c.count), true });
			const Finder::Result result = f.finder.ReplaceAll(c.replacement);
			CHECK(result.error == "");
			CHECK(result.replaced == c.count);
			CHECK(f.Text() == WithEol(c.want, eol));
			CHECK(f.document.Modified() == (f.Text() != source));
			f.Ask(SCI_UNDO);
			CHECK(f.Text() == source);
			CHECK_FALSE(f.document.Modified());
			CHECK_FALSE(f.Ask(SCI_CANUNDO));
			if (f.Ask(SCI_CANREDO)) {
				f.Ask(SCI_REDO);
			}
			CHECK(f.Text() == WithEol(c.want, eol));
		}
	}
}

TEST_CASE("「置換」を繰り返しても、同じ結果になる") {
	for (const Eol eol : { Eol::CrLf, Eol::Lf }) {
		Fixture f(eol);
		for (const Case &c : cases) {
			CAPTURE(static_cast<int>(eol));
			CAPTURE(c.pattern);
			CAPTURE(c.source);
			for (const bool counted : { true, false }) {	// 数え終えてからと、その前
				f.SetText(WithEol(c.source, eol));
				f.finder.SetQuery({});
				f.finder.SetQuery(Regex(c.pattern));
				Finder::Result result = f.finder.Replace(c.replacement);	// 一致の上にいないので、移るだけ
				CHECK(result.moved == Moved::Yes);
				CHECK(result.replaced == 0);
				int count = 0;
				while (result.moved == Moved::Yes && count < 20) {
					if (counted) {
						f.Settle();
					}
					result = f.finder.Replace(c.replacement);
					CHECK(result.error == "");
					count += result.replaced;
				}
				CHECK(count == c.count);
				CHECK(f.Text() == WithEol(c.want, eol));
				CHECK(f.document.Modified() == (c.want != std::string(c.source)));
			}
			// 1件ずつ元に戻る
			while (f.Ask(SCI_CANUNDO)) {
				f.Ask(SCI_UNDO);
			}
			CHECK(f.Text() == WithEol(c.source, eol));
		}
	}
}

TEST_CASE("最後の1件を置き換えた後") {
	Fixture f;
	f.SetText("あ x い");
	f.finder.SetQuery({ "x" });
	f.finder.Next(true);
	const Finder::Result result = f.finder.Replace("やま");
	CHECK(result.replaced == 1);
	CHECK(result.moved == Moved::No);
	CHECK(result.error == "");
	CHECK(f.Text() == "あ やま い");
	CHECK(f.Selected() == "10-10");		// 入れた文字の後ろ
	f.Update();
	CHECK(f.PaintedCurrent() == "");
	CHECK(f.finder.Replace("やま").replaced == 0);
	CHECK(f.Text() == "あ やま い");
	// 置き換えた文字に、また一致するなら、先頭に戻って見つける
	f.finder.SetQuery({ "ま" });
	f.finder.Next(true);
	CHECK(f.finder.Replace("まま").moved == Moved::Wrapped);
	CHECK(f.Selected() == "7-10");
	f.finder.SetQuery({ "まま" });
	CHECK(f.finder.Seek() == Moved::Yes);	// 移った所から絞り込む
	CHECK(f.Selected() == "7-13");

	f.SetText("ab ab");
	f.finder.SetQuery({ "ab" });
	f.finder.Next(true);
	CHECK(f.finder.Replace("x").moved == Moved::Yes);
	CHECK(f.Selected() == "2-4");
	f.finder.SetQuery({ "x" });
	CHECK(f.finder.Seek() == Moved::Wrapped);
}

TEST_CASE("次へ、前へ") {
	Fixture f;
	const std::string body = "ab AB\r\ncab\r\n日本 ab。\r\n";
	f.SetText(body);
	const auto next = [&](bool forward, Moved moved, const std::string &selected) {
		const Finder::Result result = f.finder.Next(forward);
		CHECK(result.moved == moved);
		CHECK(result.error == "");
		CHECK(result.replaced == 0);
		CHECK(f.Selected() == selected);
		CHECK(f.Ask(SCI_GETCURRENTPOS) == f.Ask(SCI_GETSELECTIONEND));
	};
	for (const bool counted : { true, false }) {	// 数えた結果を使うときと、その場で探すとき
		CAPTURE(counted);
		f.finder.Attach(&f.document, counted);
		f.Select(0, 0);

		// 大文字と小文字を区別しない
		f.finder.SetQuery({ "ab" });
		next(true, Moved::Yes, "0-2");
		next(true, Moved::Yes, "3-5");
		next(true, Moved::Yes, "8-10");
		next(true, Moved::Yes, "19-21");
		next(true, Moved::Wrapped, "0-2");
		next(false, Moved::Wrapped, "19-21");
		next(false, Moved::Yes, "8-10");
		next(false, Moved::Yes, "3-5");
		next(false, Moved::Yes, "0-2");

		// カーソルを動かすと、そこから探す
		f.Select(4, 4);
		next(true, Moved::Yes, "8-10");
		f.Select(4, 4);
		next(false, Moved::Yes, "3-5");
		f.Select(8, 10);	// 自分で選んだ所は、前へも次へも、含めない
		next(true, Moved::Yes, "19-21");
		f.Select(8, 10);
		next(false, Moved::Yes, "3-5");

		f.Select(0, 0);
		f.finder.SetQuery({ "ab", true });
		next(true, Moved::Yes, "0-2");
		next(true, Moved::Yes, "8-10");
		f.Select(0, 0);
		f.finder.SetQuery({ "ab", false, true });
		next(true, Moved::Yes, "0-2");
		next(true, Moved::Yes, "3-5");
		next(true, Moved::Yes, "19-21");
		next(true, Moved::Wrapped, "0-2");

		// 正規表現と、単語
		f.Select(0, 0);
		f.finder.SetQuery({ "[a-c]+", false, false, true });
		next(true, Moved::Yes, "0-2");
		next(true, Moved::Yes, "3-5");
		next(true, Moved::Yes, "7-10");
		f.finder.SetQuery({ "ab|cd", false, true, true });
		next(true, Moved::Yes, "19-21");
		next(true, Moved::Wrapped, "0-2");
		f.Select(0, 0);
		f.finder.SetQuery({ "日本", true, false, false });
		next(true, Moved::Yes, "12-18");
		next(true, Moved::Wrapped, "12-18");
		next(false, Moved::Wrapped, "12-18");

		// 見つからなければ、動かない
		f.Select(4, 7);
		for (const bool regex : { false, true }) {
			f.finder.SetQuery({ "ない", false, false, regex });
			next(true, Moved::No, "4-7");
			next(false, Moved::No, "4-7");
		}

		// 改行をまたぐ
		f.finder.SetQuery(Regex(R"(b\r\n.)"));
		next(true, Moved::Yes, "9-15");
		next(true, Moved::Wrapped, "9-15");
		f.Select(0, 0);
		f.finder.SetQuery({ R"(b\n.)", false, false, true });
		next(true, Moved::Yes, "4-8");
		next(false, Moved::Wrapped, "9-15");
		next(false, Moved::Yes, "4-8");

		// 長さ0の一致で止まらない。最後の改行の後ろは、行ではない
		f.Select(0, 0);
		f.finder.SetQuery(Regex("^"));
		next(true, Moved::Yes, "0-0");
		next(true, Moved::Yes, "7-7");
		next(true, Moved::Yes, "12-12");
		next(true, Moved::Wrapped, "0-0");
		next(false, Moved::Wrapped, "12-12");
		next(false, Moved::Yes, "7-7");
		f.finder.SetQuery(Regex("a*"));
		f.Select(7, 7);
		next(true, Moved::Yes, "7-7");
		next(true, Moved::Yes, "8-9");
		next(true, Moved::Yes, "9-9");
		next(true, Moved::Yes, "10-10");
		next(true, Moved::Yes, "12-12");
		next(false, Moved::Yes, "10-10");
		next(false, Moved::Yes, "9-9");
		next(false, Moved::Yes, "8-9");
		next(false, Moved::Yes, "7-7");
		f.finder.SetQuery({});
	}

	// 途中から探して、違う一致を拾わない
	f.finder.Attach(&f.document, false);
	f.SetText("aaaaa\r\naaa");
	for (const bool regex : { false, true }) {
		f.finder.SetQuery({ "aa", true, false, regex });
		f.Select(1, 1);
		next(true, Moved::Yes, "2-4");
		next(true, Moved::Yes, "7-9");
		f.Select(4, 4);
		next(false, Moved::Yes, "2-4");
	}

	// 改行をまたぐ式も、前の行から続く数え方のまま
	f.SetText("x\r\n\r\n\r\n\r\ny");
	f.finder.SetQuery(Regex("\\n\\n"));
	f.Select(3, 3);
	next(true, Moved::Yes, "5-9");
	f.Select(7, 7);
	next(false, Moved::Yes, "5-9");
	next(false, Moved::Yes, "1-5");
	f.finder.SetQuery(Regex("x\\n+y"));
	f.Select(3, 3);
	next(false, Moved::Yes, "0-10");	// カーソルのある行より先まで続く

	// 長い本文は、区切って探す。その境目にかかる一致も見つける
	const std::string kelvin = "\xE2\x84\xAA";
	const std::string word = kelvin + kelvin + kelvin + "あ";
	const std::string head = Repeat(std::string(98, '-') + "\r\n", 655);
	for (size_t gap = 20; gap < 40; gap++) {
		f.SetText(head + std::string(gap, '-') + word + "\r\n-");
		f.finder.SetQuery({});
		f.finder.SetQuery({ "kkkあ" });
		const std::string selected = Show({ { head.size() + gap, head.size() + gap + word.size() } });
		next(true, Moved::Yes, selected);
		next(false, Moved::Wrapped, selected);
	}

	// 絵文字と、大文字と小文字で長さが違う文字（K はケルビンの記号）
	f.SetText("😀a\xE2\x84\xAA" "b😀");
	f.finder.SetQuery({ "akB" });
	next(true, Moved::Yes, "4-9");
	f.finder.SetQuery(Regex("."));
	f.Select(0, 0);
	next(true, Moved::Yes, "0-4");
	next(false, Moved::Wrapped, "9-13");

	// 空の本文
	f.SetText("");
	for (const char *const text : { "a", "^", "\\n", "a*" }) {
		f.finder.SetQuery(Regex(text));
		if (f.finder.Next(true).moved == Moved::No) {
			CHECK(f.finder.ReplaceAll("b").replaced == 0);
			CHECK(f.finder.Replace("b").replaced == 0);
		}
	}
	CHECK(f.Text() == "");
}

TEST_CASE("件数と番号") {
	Fixture f;
	CHECK(f.finder.Current() == Finder::Count{ 0, 0, true });
	f.SetText("ab ab\r\nab");
	f.finder.SetQuery({ "ab" });
	CHECK(f.finder.Current() == Finder::Count{ 0, 3, true });	// 短い本文なら、すぐに数え終わる
	CHECK(f.changes > 0);
	f.finder.Next(true);
	CHECK(f.finder.Current().index == 1);
	f.finder.Next(true);
	CHECK(f.finder.Current() == Finder::Count{ 2, 3, true });
	f.changes = 0;
	f.finder.SetQuery({ "ab" });	// 同じなら、何もしない
	CHECK(f.finder.Current() == Finder::Count{ 2, 3, true });
	CHECK(f.changes == 0);

	// カーソルを動かすと、番号はなくなる
	f.Select(0, 1);
	f.Draw();
	CHECK(f.finder.Current() == Finder::Count{ 0, 3, true });
	CHECK(f.changes == 1);

	// 本文を変えると、少し置いて数え直す。それまでは、前の件数のまま
	f.finder.Next(true);
	CHECK(f.finder.Current().index == 2);
	f.Insert(0, "ab ");
	f.Draw();
	CHECK(f.finder.Current() == Finder::Count{ 0, 3, true });
	f.Pump(40);
	f.Insert(0, "ab ");
	const auto changed = Clock::now();
	while (f.finder.Current().total != 5 && Clock::now() < changed + 5s) {
		f.Pump(1);
	}
	CHECK(f.finder.Current() == Finder::Count{ 0, 5, true });
	CHECK(Clock::now() - changed > 80ms);
	CHECK_FALSE(KillTimer(f.parent.hwnd, Finder::timer));	// 時計は止まっている
	f.Ask(SCI_UNDO);
	f.Pump(300);
	CHECK(f.finder.Current().total == 4);

	// 書き間違い
	f.changes = 0;
	f.finder.SetQuery(Regex("(ab"));
	CHECK(f.finder.Error() == "( が閉じられていません");
	CHECK(f.finder.Current() == Finder::Count{ 0, 0, true });
	CHECK(f.changes == 1);
	CHECK(f.finder.Next(true).error == f.finder.Error());
	CHECK(f.finder.Replace("x").error == f.finder.Error());
	CHECK(f.finder.ReplaceAll("x").error == f.finder.Error());
	CHECK(f.finder.Seek() == Moved::No);
	f.finder.SetQuery({ "(ab", true, false, false });	// 正規表現でなければ、使える
	CHECK(f.finder.Error() == "");
	f.finder.SetQuery({});
	CHECK(f.finder.Next(true).moved == Moved::No);
	CHECK(f.finder.ReplaceAll("x").replaced == 0);
	CHECK(f.finder.Current() == Finder::Count{ 0, 0, true });

	// 置換の書き間違い。本文は変えない
	f.finder.SetQuery(Regex("ab"));
	const std::string text = f.Text();
	CHECK(f.finder.Replace("$1").error == "$1 に当たる ( ) がありません");
	CHECK(f.finder.ReplaceAll("$1").error == "$1 に当たる ( ) がありません");
	CHECK(f.Text() == text);
	// 正規表現でなければ、書いたとおりに入る
	f.finder.SetQuery({ "AB" });
	CHECK(f.finder.ReplaceAll("$1\\n").replaced == 4);
	CHECK(f.Text() == "$1\\n $1\\n $1\\n\r\n$1\\n");

	// 読み取り専用なら、何も言わずに、何もしない
	f.finder.SetQuery({ "n" });
	f.finder.Next(true);
	f.Ask(SCI_SETREADONLY, 1);
	for (const Finder::Result &result : { f.finder.Replace("x"), f.finder.ReplaceAll("x") }) {
		CHECK(result.replaced == 0);
		CHECK(result.error == "");
	}
	CHECK(f.Text() == "$1\\n $1\\n $1\\n\r\n$1\\n");
	CHECK(f.finder.Next(true).moved == Moved::Yes);
}

TEST_CASE("長い本文を数える間も、編集できる") {
	Fixture f;
	f.document.SetView({ 100, false, true });
	f.SetText(Repeat("abc,abc,abc,\r\n", 400'000));	// 100万件を超える
	f.finder.SetQuery({ ",", true });
	const Finder::Count first = f.finder.Current();
	CHECK_FALSE(first.finished);
	CHECK(first.total < Finder::countLimit);
	f.finder.Next(true);
	CHECK(f.finder.Current().index == 1);	// 数え終わっていなくても、数えた所なら番号が分かる
	f.finder.Tick();
	CHECK(f.finder.Current().total > first.total);
	f.Insert(0, ",,,");
	f.finder.Tick();
	CHECK(f.finder.Current().total < Finder::countLimit);
	CHECK(f.Settle() == Finder::Count{ 0, Finder::countLimit, false });
	CHECK_FALSE(KillTimer(f.parent.hwnd, Finder::timer));

	// 数えなかった所へも移れる。番号は分からない
	f.Select(f.Ask(SCI_GETLENGTH) - 4, f.Ask(SCI_GETLENGTH) - 4);
	CHECK(f.finder.Next(true).moved == Moved::Yes);
	CHECK(f.Selection().end == f.Ask(SCI_GETLENGTH) - 2);
	CHECK(f.finder.Current() == Finder::Count{ 0, Finder::countLimit, false });
	CHECK(f.finder.Next(false).moved == Moved::Yes);
	CHECK(f.finder.Next(true).moved == Moved::Yes);
	CHECK(f.finder.Next(true).moved == Moved::Wrapped);
	CHECK(f.finder.Current().index == 1);

	// ちょうど100万件なら、数え終わる
	f.SetText(Repeat("abc,,\r\n", Finder::countLimit / 2));
	CHECK(f.Settle() == Finder::Count{ 0, Finder::countLimit, true });

	// 時計で進めても、数え終わったら止まる
	f.SetText(Repeat("a\r\n", 300'000));
	f.Ask(SCI_SETFIRSTVISIBLELINE, 299'999);
	f.finder.SetQuery(Regex(R"(a\n)"));
	CHECK(f.PaintedMatches() == "");	// 改行をまたぐ式は、数えた所から塗る
	for (int i = 0; i < 100 && !(f.finder.Current() == Finder::Count{ 0, 300'000, true }); i++) {
		f.Pump(100);
	}
	CHECK(f.finder.Current() == Finder::Count{ 0, 300'000, true });
	CHECK_FALSE(KillTimer(f.parent.hwnd, Finder::timer));
	CheckPaint(f, Expected(f.Text(), Regex(R"(a\n)")));
	f.parent.ticks = 0;
	f.Pump(200);
	CHECK(f.parent.ticks == 0);

	// 本文が変わって数え直す間は、前の塗りを残す。消すと、打つたびに点滅する
	const std::string painted = f.PaintedMatches();
	CHECK(painted != "");
	f.Insert(0, "b");
	f.Update();
	CHECK(f.Painted(Document::matchIndicator).size() == 1);
	f.finder.Tick();
	CHECK_FALSE(f.finder.Current().finished);
	CHECK(f.Painted(Document::matchIndicator).size() == 1);
	f.Settle();
	CheckPaint(f, Expected(f.Text(), Regex(R"(a\n)")));
	// 範囲か言葉を変えたら、残さない
	const size_t end = f.Ask(SCI_GETLENGTH) - 9;
	f.Select(0, end);
	REQUIRE(f.finder.SetScope(true));
	CHECK_FALSE(f.finder.Current().finished);
	CHECK(f.PaintedMatches() == "");
	f.finder.SetScope(false);
	f.Settle();
	CHECK(f.PaintedMatches() != "");
	f.finder.SetQuery(Regex(R"(\na)"));
	CHECK(f.PaintedMatches() == "");
}

TEST_CASE("入力の途中の移動") {
	Fixture f;
	f.SetText("ab abc\r\nabcd ab\r\nxyz");
	f.Select(1, 1);
	const auto type = [&](const char *text, Moved moved, const std::string &selected) {
		CAPTURE(text);
		f.finder.SetQuery({ text });
		CHECK(f.finder.Seek() == moved);
		CHECK(f.Selected() == selected);
	};
	type("a", Moved::Yes, "3-4");
	type("ab", Moved::Yes, "3-5");
	type("abc", Moved::Yes, "3-6");
	type("abcd", Moved::Yes, "8-12");		// 同じ所から絞り込む
	type("abcde", Moved::No, "1-1");		// なければ、元の所へ戻る
	type("abc", Moved::Yes, "3-6");
	type("", Moved::No, "1-1");
	type("xyz", Moved::Yes, "17-20");

	// 次へ移った後は、そこから
	type("ab", Moved::Yes, "3-5");
	f.finder.Next(true);
	CHECK(f.Selected() == "8-10");
	type("abc", Moved::Yes, "8-11");
	type("abx", Moved::No, "8-10");
	f.Select(14, 13);	// 自分でカーソルを動かした後は、そこから
	type("ab", Moved::Yes, "13-15");
	type("xyz", Moved::Yes, "17-20");
	type("abc", Moved::Wrapped, "3-6");		// 後ろになければ、先頭から
	type("zz", Moved::No, "13-14");
	CHECK(f.Ask(SCI_GETANCHOR) == 14);		// 選び方も戻る

	// 式を書きかけの間は、動かない
	f.finder.SetQuery(Regex("a"));
	f.finder.Seek();
	CHECK(f.Selected() == "13-14");
	f.finder.SetQuery(Regex("a("));
	CHECK(f.finder.Seek() == Moved::No);
	CHECK(f.Selected() == "13-14");

	// 選んだ言葉で探し始めると、その場にとどまる
	f.Select(8, 12);
	type("abcd", Moved::Yes, "8-12");
	CHECK(f.finder.Current() == Finder::Count{ 1, 1, true });

	// 本文が変わったら、今のカーソルから
	f.Insert(0, "123");
	CHECK(f.Selected() == "15-15");
	type("ab", Moved::Yes, "16-18");
}

TEST_CASE("選択範囲") {
	Fixture f;
	f.SetText("a1a\r\na2a\r\na3a\r\na4a");
	f.finder.SetQuery({ "a" });
	CHECK_FALSE(f.finder.SetScope(true));	// 選んでいない
	f.finder.Next(true);
	CHECK_FALSE(f.finder.SetScope(true));	// 選んでいるのは、今の一致
	CHECK_FALSE(f.finder.Scoped());
	CHECK(f.finder.Current().total == 8);

	// 行の途中から、行の途中まで
	f.changes = 0;
	f.Select(2, 12);
	CHECK(f.finder.SetScope(true));
	CHECK(f.finder.Scoped());
	CHECK(f.changes > 0);
	CHECK(f.finder.Current() == Finder::Count{ 0, 4, true });
	CHECK(f.PaintedMatches() == "2-3 5-6 7-8 10-11");
	for (const char *const selected : { "2-3", "5-6", "7-8", "10-11" }) {	// オンにした直後は、範囲の先頭から
		CHECK(f.finder.Next(true).moved == Moved::Yes);
		CHECK(f.Selected() == selected);
	}
	CHECK(f.finder.Next(true).moved == Moved::Wrapped);
	CHECK(f.Selected() == "2-3");
	CHECK(f.finder.Next(false).moved == Moved::Wrapped);
	CHECK(f.Selected() == "10-11");
	f.Select(17, 17);	// 範囲の外から
	CHECK(f.finder.Next(false).moved == Moved::Yes);
	CHECK(f.Selected() == "10-11");
	f.Select(17, 17);
	CHECK(f.finder.Next(true).moved == Moved::Wrapped);
	CHECK(f.Selected() == "2-3");

	// 長さが変わっても、範囲は同じ所を指す
	CHECK(f.finder.ReplaceAll("<aa>").replaced == 4);
	CHECK(f.Text() == "a1<aa>\r\n<aa>2<aa>\r\n<aa>3a\r\na4a");
	CHECK(f.Settle().total == 8);
	CHECK(f.finder.ReplaceAll("").replaced == 8);
	CHECK(f.Text() == "a1<>\r\n<>2<>\r\n<>3a\r\na4a");
	CHECK(f.Settle().total == 0);
	f.Ask(SCI_UNDO);
	f.Ask(SCI_UNDO);
	CHECK(f.Settle().total == 4);
	CHECK(f.PaintedMatches() == "2-3 5-6 7-8 10-11");
	f.Ask(SCI_REDO);
	CHECK(f.Settle().total == 8);
	f.Ask(SCI_UNDO);
	CHECK(f.Settle() == Finder::Count{ 1, 4, true });	// 「すべて置換」をする前の一致に戻り、続きができる
	CHECK(f.Selected() == "2-3");
	while (f.finder.Replace("<aa>").moved == Moved::Yes) {
	}
	CHECK(f.Text() == "a1<aa>\r\n<aa>2<aa>\r\n<aa>3a\r\na4a");
	CHECK(f.Settle().total == 8);

	// 範囲の外での編集
	f.Insert(0, "aaa\r\n");
	f.Update();
	const std::string painted = f.PaintedMatches();
	CHECK(f.Settle().total == 8);
	CHECK(f.PaintedMatches() == painted);	// 数え直す前から、範囲の中だけを塗る
	f.Insert(f.Ask(SCI_GETLENGTH), "aaa");
	CHECK(f.Settle().total == 8);
	f.Ask(SCI_DELETERANGE, 0, 5);
	CHECK(f.Settle().total == 8);
	f.Ask(SCI_DELETERANGE, 0, 4);	// 範囲の先頭にかかる
	CHECK(f.Settle().total == 7);
	CHECK(f.finder.SetScope(true));	// 選び直していなければ、そのまま
	CHECK_FALSE(f.finder.SetScope(false));
	CHECK(f.Settle().total == 13);

	// 範囲に丸ごと収まるものだけ。行の先頭で終わるなら、その行は入らない
	f.SetText("ab\r\nab\r\nab\r\n");
	f.Select(8, 1);
	f.finder.SetQuery(Regex("^"));
	REQUIRE(f.finder.SetScope(true));
	CHECK(f.finder.ReplaceAll("・").replaced == 1);
	CHECK(f.Text() == "ab\r\n・ab\r\nab\r\n");
	f.finder.SetQuery(Regex(R"(\w+)"));
	CHECK(f.Settle().total == 2);
	f.finder.SetQuery(Regex(R"(ab)"));
	CHECK(f.Settle().total == 1);
	f.finder.SetQuery(Regex(R"(b\n・)"));
	CHECK(f.finder.ReplaceAll("$0").replaced == 1);
	f.finder.SetQuery(Regex("・"));		// 先頭に入れた文字も、範囲の中
	CHECK(f.finder.ReplaceAll("").replaced == 1);

	// 端にかかる一致は、対象にしない
	f.SetText("abab");
	f.finder.SetScope(false);
	f.Select(1, 3);
	REQUIRE(f.finder.SetScope(true));
	for (const bool matchCase : { true, false }) {
		f.finder.SetQuery({ "ab", matchCase });
		CHECK(f.finder.Current().total == 0);
		CHECK(f.finder.Next(true).moved == Moved::No);
		CHECK(f.finder.ReplaceAll("x").replaced == 0);
		f.finder.SetQuery({ "ba", matchCase });
		CHECK(f.finder.Current().total == 1);
	}

	// 本文を替えると外れる
	f.finder.Attach(&f.document, true);
	CHECK_FALSE(f.finder.Scoped());
}

TEST_CASE("範囲の端を書き換え、元に戻しても、範囲の外は入らない") {
	Fixture f;
	const std::string body = "見出し a\r\n1行目 a\r\n2行目 a\r\n合計 a\r\n末尾 a";
	const auto head = [&](size_t line) { return f.Ask(SCI_POSITIONFROMLINE, line); };
	const auto erase = [&](size_t start, size_t end) { f.Ask(SCI_DELETERANGE, start, end - start); };
	struct Item {
		const char *name;
		std::function<void()> edit;
		size_t count;		// 書き換えた後の件数
	};
	const std::vector<Item> items = {
		{ "次の行の中身を消す", [&] { erase(head(3), head(4) - 2); }, 4 },
		{ "次の行を1文字消す", [&] { erase(head(3), head(3) + 3); }, 4 },
		{ "次の行の途中まで消す", [&] { erase(head(2), head(3) + 3); }, 2 },
		{ "前の行とつなぐ", [&] { erase(head(1) - 2, head(1)); }, 3 },
		{ "範囲を丸ごと消す", [&] { erase(head(1), head(3)); }, 0 },
		{ "すべて消す", [&] { f.Ask(SCI_CLEARALL); }, 0 },
		{ "中と端を、まとめて消す", [&] { f.Ask(SCI_BEGINUNDOACTION); erase(head(2), head(2) + 1); erase(head(3), head(3) + 3); erase(head(1) - 2, head(1)); f.Ask(SCI_ENDUNDOACTION); }, 3 },
		// 行を丸ごと選んだ範囲の、すぐ後ろに書いたものは、次の行のもの
		{ "次の行の先頭に書く", [&] { f.Insert(head(3), "※a"); }, 4 },
		{ "次の行の前に、行を足す", [&] { f.Insert(head(3), "足した a\r\n"); }, 4 },
		{ "3行を字下げする", [&] { f.Select(head(1), head(4)); f.document.Send(WM_KEYDOWN, VK_TAB, 1); }, 4 },
		{ "範囲の最後の行に足す", [&] { f.Insert(head(3) - 2, " a\r\n足した a"); }, 7 },
		{ "範囲の先頭に書く", [&] { f.Insert(head(1), "・a"); }, 5 },
	};
	for (const Item &item : items) {
		CAPTURE(item.name);
		f.SetText(body);
		f.finder.SetScope(false);
		f.finder.SetQuery(Regex("a|^"));
		f.Select(head(1), head(3));
		REQUIRE(f.finder.SetScope(true));
		REQUIRE(f.finder.Current().total == 4);
		const size_t start = f.Ask(SCI_GETUNDOCURRENT);
		item.edit();
		const std::string edited = f.Text();
		CHECK(f.Settle().total == item.count);
		for (int i = 0; i < 2; i++) {
			f.Ask(SCI_UNDO);
			CHECK(f.Text() == body);
			CHECK(f.Ask(SCI_GETUNDOCURRENT) == start);
			CHECK(f.Settle().total == 4);
			f.Ask(SCI_REDO);
			CHECK(f.Text() == edited);
			CHECK(f.Settle().total == item.count);
		}
		f.Ask(SCI_UNDO);
		CHECK(f.finder.ReplaceAll("$0-").replaced == 4);
		CHECK(f.Text() == "見出し a\r\n-1行目 a-\r\n-2行目 a-\r\n合計 a\r\n末尾 a");
	}

	// 貼り付けた中を範囲にし、貼り付ける前まで戻してから、やり直す
	f.SetText("売上\r\n");
	f.Insert(f.Ask(SCI_GETLENGTH), body);
	f.finder.SetScope(false);
	f.Select(head(2), head(4));
	REQUIRE(f.finder.SetScope(true));
	CHECK(f.finder.ReplaceAll("-").replaced == 4);
	f.Ask(SCI_UNDO);
	f.Ask(SCI_UNDO);
	CHECK(f.Text() == "売上\r\n");
	f.Ask(SCI_REDO);
	CHECK(f.Settle().total == 4);

	// 自分で置き換えた文字は、範囲の最後の行を丸ごと置き換えても、範囲に残る
	for (const bool all : { true, false }) {
		f.SetText(body);
		f.finder.SetScope(false);
		f.Select(head(1), head(3));
		REQUIRE(f.finder.SetScope(true));
		f.finder.SetQuery(Regex(R"(2行目 a\n)"));
		f.finder.Next(true);
		const std::string text = R"(3行目 a\n4行目 a\n)";
		CHECK((all ? f.finder.ReplaceAll(text) : f.finder.Replace(text)).replaced == 1);
		f.finder.SetQuery(Regex("a|^"));
		CHECK(f.Settle().total == 6);
	}

	// 改行の種類を変えて保存した後、置き換える前まで戻してから、やり直しても
	f.SetText(body);
	f.finder.SetScope(false);
	f.Select(head(1), head(3));
	REQUIRE(f.finder.SetScope(true));
	f.finder.SetQuery(Regex(R"(2行目 a\n)"));
	CHECK(f.finder.ReplaceAll(R"(3行目 a\n4行目 a\n)").replaced == 1);
	const std::string replaced = f.Text();
	REQUIRE(f.document.Save((root / L"改行を変える.txt").wstring(), { codec::Encoding::Utf8, false, Eol::Lf }).error == ERROR_SUCCESS);
	f.finder.SetQuery(Regex("a|^"));
	CHECK(f.Settle().total == 6);
	f.Ask(SCI_UNDO);
	CHECK(f.Text() == replaced);
	CHECK(f.Settle().total == 6);
	f.Ask(SCI_UNDO);
	CHECK(f.Text() == body);
	CHECK(f.Settle().total == 4);
	f.Ask(SCI_REDO);
	CHECK(f.Text() == replaced);
	CHECK(f.Settle().total == 6);

	// 範囲を決め直したら、その前の本文まで戻しても、前の範囲にはならない
	f.SetText(body);
	f.finder.SetScope(false);
	f.Select(head(1), head(3));
	REQUIRE(f.finder.SetScope(true));
	f.Insert(0, "・");
	f.finder.SetScope(false);
	f.Select(head(4), f.Ask(SCI_GETLENGTH));
	REQUIRE(f.finder.SetScope(true));
	f.Ask(SCI_UNDO);
	CHECK(f.Text() == body);
	CHECK(f.Settle().total == 2);

	// 範囲を決める前に打った文字とは、まとまって戻らない
	f.SetText("");
	f.document.Send(SCI_ADDTEXT, 1, reinterpret_cast<LPARAM>("a"));
	f.finder.SetScope(false);
	f.Select(0, 1);
	REQUIRE(f.finder.SetScope(true));
	f.Select(1, 1);
	f.document.Send(SCI_ADDTEXT, 1, reinterpret_cast<LPARAM>("b"));
	f.Ask(SCI_UNDO);
	CHECK(f.Text() == "a");
}

TEST_CASE("乱数で書き換え、元に戻し、やり直しても、範囲の中と外は入れ替わらない") {
	struct Letter {
		char code;
		int id;
	};
	using Body = std::vector<Letter>;
	std::mt19937 random(20261226);
	const auto below = [&](size_t count) { return random() % count; };
	const std::vector<std::string> pieces = { "a", "b", "あ", " ", "ab", "\r\n", "\r\n", "c" };
	const auto some = [&](size_t count) {
		std::string out;
		for (; count > 0; count--) {
			out += pieces[below(pieces.size())];
		}
		return out;
	};
	Fixture f;
	f.finder.SetQuery(Regex("."));
	int letters = 0, scopes = 0, checked = 0;
	std::string wrong;		// 最初の違いと、そこまでにしたこと。1つずつ CHECK すると遅い
	for (int round = 0; round < 600 && wrong.empty(); round++) {
		Body body;
		std::map<int, bool> inside;		// 文字ごとの、範囲の中か外か。端に足した文字のように、どちらでもよければ、ない
		std::string log;
		// 文字の途中と、CRLFの間を避けて、位置を選ぶ
		const auto after = [&](size_t at) {
			while (at < body.size() && ((static_cast<unsigned char>(body[at].code) & 0xC0) == 0x80 || body[at].code == '\n')) {
				at++;
			}
			return std::min(at, body.size());
		};
		const auto insert = [&](size_t at, const std::string &text) {
			Body added;
			for (const char code : text) {
				added.push_back({ code, letters++ });
			}
			body.insert(body.begin() + static_cast<std::ptrdiff_t>(at), added.begin(), added.end());
			return added;
		};
		const auto text = [&] {
			std::string out;
			for (const Letter &each : body) {
				out += each.code;
			}
			return out;
		};
		insert(0, some(4 + below(14)));
		f.finder.Attach(&f.document, true);		// 前の範囲を外す
		f.SetText(text());
		std::vector<Body> history = { body };	// 元に戻す、やり直すで行き来する本文
		size_t now = 0;
		size_t ranges = 0;
		// 範囲を決める前にも、何度か書き換える
		const size_t before = below(4);
		for (size_t step = 0; step < before + 9 && wrong.empty(); step++) {
			const size_t kind = below(10);
			if (step == before) {
				const size_t first = after(below(body.size() + 1)), last = after(below(body.size() + 1));
				if (kind < 3) {
					f.Ask(SCI_SETRECTANGULARSELECTIONANCHOR, first);
					f.Ask(SCI_SETRECTANGULARSELECTIONCARET, last);
				} else {
					f.Select(first, last);
				}
				if (!f.finder.SetScope(true)) {
					break;
				}
				for (const Letter &each : body) {
					inside[each.id] = false;
				}
				for (size_t i = 0; i < f.Ask(SCI_GETSELECTIONS); i++) {
					const Match range = { f.Ask(SCI_GETSELECTIONNSTART, i), f.Ask(SCI_GETSELECTIONNEND, i) };
					ranges += range.start < range.end ? 1 : 0;
					for (size_t at = range.start; at < range.end; at++) {
						inside[body[at].id] = true;
					}
				}
				scopes++;
				log += "範囲 " + Show({ { first, last } });
			} else if (kind < 4) {
				// 両隣がどちらも中か、どちらも外なら、入れた文字も同じ側になる。
				// 中の文字がすべて消えた範囲は、どこにあるか分からないので、そのときの外は、どちらでもよいことにする
				enum { outside, within, either };
				const auto side = [&](size_t at) {
					const auto found = at < body.size() ? inside.find(body[at].id) : inside.end();
					return at >= body.size() ? outside : found == inside.end() ? either : found->second ? within : outside;
				};
				size_t left = 0;
				for (size_t i = 0; i < body.size(); i++) {
					left += side(i) == within && (i == 0 || side(i - 1) != within) ? 1 : 0;
				}
				const size_t at = after(below(body.size() + 1));
				const auto next = side(at);
				const bool sure = step > before && next == (at == 0 ? outside : side(at - 1)) && (next == within || (next == outside && left == ranges));
				const std::string added = some(1 + below(3));
				for (const Letter &each : insert(at, added)) {
					if (sure) {
						inside[each.id] = next == within;
					}
				}
				f.Ask(SCI_BEGINUNDOACTION);
				f.Insert(at, added);
				f.Ask(SCI_ENDUNDOACTION);
				log += "、入れる " + std::to_string(at);
			} else if (kind < 7) {
				const size_t first = after(below(body.size() + 1)), last = after(first + 1 + below(8));
				if (first == last) {
					continue;
				}
				body.erase(body.begin() + static_cast<std::ptrdiff_t>(first), body.begin() + static_cast<std::ptrdiff_t>(last));
				f.Ask(SCI_BEGINUNDOACTION);
				f.Ask(SCI_DELETERANGE, first, last - first);
				f.Ask(SCI_ENDUNDOACTION);
				log += "、消す " + Show({ { first, last } });
			} else if (kind < 9 ? now > 0 : now + 1 < history.size()) {
				now = kind < 9 ? now - 1 : now + 1;
				body = history[now];
				f.Ask(kind < 9 ? SCI_UNDO : SCI_REDO);
				log += kind < 9 ? "、元に戻す" : "、やり直す";
			}
			if (step != before && kind < 7) {
				history.resize(++now);
				history.push_back(body);
			}
			REQUIRE(f.Text() == text());
			if (f.Ask(SCI_GETLINECOUNT) > f.Ask(SCI_LINESONSCREEN)) {
				break;		// 見えない所は、塗られない
			}
			if (step < before) {
				continue;
			}
			f.Settle();
			const std::vector<Match> painted = f.Painted(Document::matchIndicator);
			for (size_t i = 0; i < body.size(); i++) {
				const auto known = inside.find(body[i].id);
				const bool shown = std::any_of(painted.begin(), painted.end(), [&](const Match &each) { return each.start <= i && i < each.end; });
				if (body[i].code != '\r' && body[i].code != '\n' && known != inside.end() && known->second != shown) {
					wrong = log + (shown ? "：外が入った " : "：中が外れた ") + std::to_string(i);
				}
			}
			checked++;
		}
	}
	CHECK(wrong == "");
	CHECK(scopes > 300);
	CHECK(checked > 2000);
}

TEST_CASE("矩形選択の範囲") {
	Fixture f;
	const std::string body = "aa|aa|aa\r\naa|aa|aa\r\n\r\naa|a\r\naa|aa|aa";
	const auto select = [&](size_t anchor, size_t caret) {
		f.Ask(SCI_SETRECTANGULARSELECTIONANCHOR, anchor);
		f.Ask(SCI_SETRECTANGULARSELECTIONCARET, caret);
	};
	const size_t last = body.rfind("aa|aa|aa");
	for (const bool upward : { false, true }) {
		CAPTURE(upward);
		f.SetText(body);
		f.finder.SetQuery({ "a" });
		select(upward ? last + 5 : 3, upward ? 3 : last + 5);
		REQUIRE(f.finder.SetScope(true));
		CHECK(f.finder.Current().total == 7);
		CHECK(f.PaintedMatches() == "3-5 13-15 25-26 31-33");
		CHECK(f.finder.Next(true).moved == Moved::Yes);
		CHECK(f.Selected() == "3-4");
		CHECK(f.finder.Next(false).moved == Moved::Wrapped);
		CHECK(f.Selected() == "32-33");

		CHECK(f.finder.ReplaceAll("[a]").replaced == 7);
		const std::string replaced = "aa|[a][a]|aa\r\naa|[a][a]|aa\r\n\r\naa|[a]\r\naa|[a][a]|aa";
		CHECK(f.Text() == replaced);
		CHECK(f.Settle().total == 7);
		// 元に戻しても、列は混ざらない
		f.Ask(SCI_UNDO);
		CHECK(f.Text() == body);
		CHECK(f.Settle().total == 7);
		CHECK(f.PaintedMatches() == "3-5 13-15 25-26 31-33");
		f.Ask(SCI_REDO);
		CHECK(f.Text() == replaced);
		CHECK(f.Settle().total == 7);
		f.finder.SetQuery(Regex("$"));
		CHECK(f.finder.ReplaceAll("!").replaced == 1);	// 範囲の終わりが、行の終わりと重なるのは1つだけ
		CHECK(f.Text() == "aa|[a][a]|aa\r\naa|[a][a]|aa\r\n\r\naa|[a]!\r\naa|[a][a]|aa");
		f.finder.SetScope(false);
	}

	// 間が消えたら、つながる
	f.SetText("aaa\r\naaa\r\naaa");
	f.finder.SetQuery({ "aa" });
	select(1, 12);
	REQUIRE(f.finder.SetScope(true));
	CHECK(f.finder.Current().total == 0);
	f.Ask(SCI_DELETERANGE, 2, 4);
	CHECK(f.Text() == "aaaa\r\naaa");
	CHECK(f.Settle().total == 1);
	CHECK(f.finder.ReplaceAll("b").replaced == 1);
	CHECK(f.Text() == "aba\r\naaa");

	// 矩形に選んだまま置き換えると、カーソルだけを残す
	f.SetText(body);
	f.finder.SetScope(false);
	select(3, 15);
	f.finder.SetQuery({ "a" });
	REQUIRE(f.finder.SetScope(true));
	CHECK(f.finder.ReplaceAll("b").replaced == 4);
	CHECK(f.Text().starts_with("aa|bb|aa\r\naa|bb|aa\r\n"));
	CHECK(f.Ask(SCI_GETSELECTIONS) == 1);
	CHECK_FALSE(f.Ask(SCI_SELECTIONISRECTANGLE));
	CHECK(f.Selected() == "15-15");

	// 見つからなければ、範囲の先頭へ戻る
	f.SetText(body);
	select(13, 5);
	f.finder.SetQuery({ "a" });
	REQUIRE(f.finder.SetScope(true));
	CHECK(f.finder.Seek() == Moved::Yes);
	CHECK(f.Selected() == "3-4");
	f.finder.SetQuery({ "ない" });
	CHECK(f.finder.Seek() == Moved::No);
	CHECK(f.Selected() == "3-3");
}

TEST_CASE("見えている一致だけを塗る") {
	Fixture f;
	const std::string body = Lines(500);
	f.SetText(body);
	f.Draw();
	const Finder::Query plain = { "対象" };
	f.finder.SetQuery(plain);
	const std::vector<Match> matches = Expected(body, plain);
	CHECK(f.finder.Current().total == 250);
	CheckPaint(f, matches);
	CHECK_FALSE(f.document.Modified());
	CHECK_FALSE(f.Ask(SCI_CANUNDO));

	// スクロール、大きさ、文字サイズ、折り返し
	for (const size_t line : std::vector<size_t>{ 30, 33, 250, 249, 480, 0 }) {
		CAPTURE(line);
		f.Ask(SCI_SETFIRSTVISIBLELINE, line);
		f.Draw();
		CheckPaint(f, matches);
	}
	f.document.Place({ 0, 0, 90, 300 });
	f.Draw();
	CheckPaint(f, matches);
	f.document.Place({ 0, 0, 700, 560 });
	f.Draw();
	f.Draw();
	CheckPaint(f, matches);
	for (const View &view : { View{ 50, true, true }, View{ 200, true, false }, View{ 50, false, true } }) {
		f.document.SetView(view);
		f.Draw();
		f.Draw();
		CheckPaint(f, matches);
	}

	// 折り返しの計算を待たずに、描く途中で行が短くなっても、塗り残さない
	f.document.SetView({ 100, true, true });
	f.document.Place({ 0, 0, 90, 500 });
	f.Ask(SCI_SETFIRSTVISIBLELINE, f.Ask(SCI_VISIBLEFROMDOCLINE, 100));
	f.Draw();
	CheckPaint(f, matches);
	SetWindowPos(f.document.Window(), nullptr, 0, 0, 700, 500, SWP_NOZORDER | SWP_NOACTIVATE);
	f.Draw();
	CheckPaint(f, matches);
	CHECK(GetUpdateRect(f.document.Window(), nullptr, FALSE));	// 後から塗ったので、もう一度描く
	for (int i = 0; i < 5; i++) {
		f.Draw();
	}
	CHECK_FALSE(GetUpdateRect(f.document.Window(), nullptr, FALSE));	// 描き直しを続けない
	CheckPaint(f, matches);
	f.Ask(SCI_SETFIRSTVISIBLELINE, 0);
	f.Draw();

	// 今の一致
	CHECK(f.PaintedCurrent() == "");
	f.finder.Next(true);
	CHECK(f.PaintedCurrent() == f.Selected());
	f.finder.Next(true);
	CHECK(f.PaintedCurrent() == f.Selected());
	f.Select(0, 0);
	f.Draw();
	CHECK(f.PaintedCurrent() == "");

	// 言葉を変えると、前の塗りは残らない。長さ0の一致は塗らない
	const Finder::Query other = Regex("^2.* |の.");
	f.finder.SetQuery(other);
	CheckPaint(f, Expected(body, other));
	f.finder.SetQuery(Regex("^"));
	CHECK(f.PaintedMatches() == "");
	const Finder::Query across = Regex(R"(行\r\n\d)");
	f.finder.SetQuery(across);
	CheckPaint(f, Expected(body, across));
	f.finder.SetQuery(Regex("("));
	CHECK(f.PaintedMatches() == "");

	// 編集。塗った所の隣に打っても、広がらない
	f.document.SetView({ 100, true, true });
	f.Select(0, 0);
	for (const Finder::Query &query : { plain, Regex("対象"), Regex("対象の行\\n") }) {
		CAPTURE(query.text);
		f.finder.SetQuery(query);
		const size_t end = Expected(body, query)[0].end;
		f.Insert(end, "x");
		f.Draw();
		CHECK(f.Ask(SCI_INDICATORVALUEAT, Document::matchIndicator, end - 1));
		CHECK_FALSE(f.Ask(SCI_INDICATORVALUEAT, Document::matchIndicator, end));
		f.Settle();
		CheckPaint(f, Expected(f.Text(), query));
		f.Insert(matches[1].start + 3, "x");
		f.Draw();
		f.Settle();
		CheckPaint(f, Expected(f.Text(), query));
		f.Ask(SCI_UNDO);
		f.Ask(SCI_UNDO);
		CHECK(f.Text() == body);
		CHECK_FALSE(f.document.Modified());
		f.Draw();
		f.Settle();
		CheckPaint(f, Expected(body, query));
	}

	// 長さが変わらない編集でも、描くときには直っている
	f.finder.SetQuery(plain);
	f.Ask(SCI_SETTARGETRANGE, matches[0].start, matches[0].start + 3);
	f.document.Send(SCI_REPLACETARGET, 3, reinterpret_cast<LPARAM>("大"));
	f.Draw();
	CheckPaint(f, Expected(f.Text(), plain));
	f.Ask(SCI_UNDO);

	// 何もない状態、帯を閉じた後
	f.finder.SetQuery({});
	CHECK(f.PaintedMatches() == "");
	f.finder.SetQuery(plain);
	f.finder.Next(true);
	f.Ask(SCI_SETFIRSTVISIBLELINE, 100);
	f.Draw();
	f.finder.Attach(&f.document, false);
	CHECK(f.PaintedMatches() == "");
	CHECK(f.PaintedCurrent() == "");
	CHECK(f.finder.Current() == Finder::Count{ 0, 0, true });
	CHECK(f.finder.Next(true).moved == Moved::Yes);
	f.Draw();
	CHECK(f.PaintedMatches() == "");
	CHECK(f.PaintedCurrent() == "");
	CHECK_FALSE(KillTimer(f.parent.hwnd, Finder::timer));

	// 数えかけで閉じる
	f.finder.Attach(&f.document, true);
	f.Insert(0, "x");
	f.finder.Attach(nullptr, false);
	CHECK_FALSE(KillTimer(f.parent.hwnd, Finder::timer));
	CHECK(f.PaintedMatches() == "");
	f.finder.Tick();
	CHECK(f.finder.Next(true).moved == Moved::No);
	CHECK(f.finder.Replace("").replaced == 0);
	CHECK(f.finder.ReplaceAll("").replaced == 0);
	CHECK(f.finder.Seek() == Moved::No);
	CHECK_FALSE(f.finder.SetScope(true));
}

TEST_CASE("本文で選んでいる所は、一致していても塗らない") {
	Fixture f;
	f.SetText("サーバー サーバー\r\nサーバー");
	f.finder.SetQuery({ "サーバ" });
	const std::string all = "0-9 13-22 27-36";
	CHECK(f.PaintedMatches() == all);
	SetFocus(f.document.Window());
	f.finder.Next(true);
	CHECK(f.PaintedMatches() == all);
	CHECK(f.PaintedCurrent() == "0-9");
	f.Select(0, 12);		// 今の一致から、選ぶ所を広げる
	f.Update();
	CHECK(f.PaintedMatches() == "13-22 27-36");
	CHECK(f.PaintedCurrent() == "");
	f.Select(30, 16);
	f.Update();
	CHECK(f.PaintedMatches() == "0-9 13-16 30-36");
	SetFocus(f.parent.hwnd);	// 帯へ移れば、選択範囲の中の一致も、塗って見せる
	CHECK(f.PaintedMatches() == all);
	SetFocus(f.document.Window());
	CHECK(f.PaintedMatches() == "0-9 13-16 30-36");
	f.Ask(SCI_SETRECTANGULARSELECTIONANCHOR, 3);
	f.Ask(SCI_SETRECTANGULARSELECTIONCARET, 33);
	f.Update();
	CHECK(f.PaintedMatches() == "0-3 6-9 13-22 27-30 33-36");
	f.Select(3, 3);
	f.Update();
	CHECK(f.PaintedMatches() == all);

	// 何万行も矩形に選んでいても、見えている所だけを調べる
	const size_t rows = 20'000;
	f.document.SetView({ 100, false, true });
	f.SetText(Repeat("ab ab\r\n", static_cast<int>(rows)));
	f.finder.SetQuery({ "ab" });
	for (const bool upward : { false, true }) {
		CAPTURE(upward);
		const size_t last = f.Ask(SCI_POSITIONFROMLINE, rows - 1) + 2;
		f.Ask(SCI_SETRECTANGULARSELECTIONANCHOR, upward ? last : 0);
		f.Ask(SCI_SETRECTANGULARSELECTIONCARET, upward ? 0 : last);
		REQUIRE(f.Ask(SCI_GETSELECTIONS) == rows);
		f.Ask(SCI_SETFIRSTVISIBLELINE, rows / 2);
		f.Update();
		CHECK(f.PaintedMatches().starts_with("70003-70005 70010-70012 "));
		CHECK(Taken([&] {
			for (int i = 0; i < 10; i++) {
				f.Update();
			}
		}) < 100);
	}
}

TEST_CASE("とても長い行は、見えている所だけを塗る") {
	Fixture f;
	std::string line;
	for (int i = 0; line.size() < 20'000; i++) {
		line += "{\"番号\":" + std::to_string(i) + "},";
	}
	line += Repeat("aba", 2000);
	const std::string body = "短い行 1\r\n" + line + "\r\n短い行 2\r\n" + line + "\r\n短い行 3\r\n";
	const auto matched = [&](const std::vector<Match> &matches, size_t position) {
		return std::any_of(matches.begin(), matches.end(), [&](const Match &match) { return match.start <= position && position < match.end; });
	};
	for (const bool wrap : { true, false }) {
		f.document.SetView({ 100, wrap, true });
		f.SetText(body);
		f.Ask(SCI_ENSUREVISIBLE, 5);
		for (const Finder::Query &query : { Regex("\\d+"), Finder::Query{ "番号" }, Regex("\\},\\{"), Regex(R"(a\r\n短)"), Regex("aba.") }) {
			f.finder.SetQuery(query);
			const std::vector<Match> matches = Expected(body, query);
			CHECK(f.Settle().total == matches.size());
			f.Insert(body.size(), "x");		// 数え直すまでは、見えている所だけを調べて塗る
			for (const size_t row : wrap ? std::vector<size_t>{ 0, 20, 150, 10'000 } : std::vector<size_t>{ 0, 1 }) {
				f.Ask(SCI_SETFIRSTVISIBLELINE, row);
				f.Ask(SCI_SETXOFFSET, wrap ? 0 : row == 0 ? 3000 : 150'000);
				if (query.text.find("\\n") != std::string::npos) {
					f.Settle();
				}
				f.Draw();
				CAPTURE(query.text);
				CAPTURE(wrap);
				CAPTURE(row);
				int seen = 0;
				int wrong = 0;
				for (size_t y = 5; y < 500; y += f.Ask(SCI_TEXTHEIGHT)) {
					for (size_t x = 60; x < 700; x += 3) {
						const LRESULT position = f.document.Send(SCI_CHARPOSITIONFROMPOINTCLOSE, x, static_cast<LPARAM>(y));
						if (position >= 0) {
							seen++;
							wrong += matched(matches, static_cast<size_t>(position)) != (f.Ask(SCI_INDICATORVALUEAT, Document::matchIndicator, static_cast<size_t>(position)) == 1) ? 1 : 0;
						}
					}
				}
				CHECK(seen > 300);
				CHECK(wrong == 0);
				CHECK(f.Painted(Document::matchIndicator).size() < 600);
			}
		}
	}
}

TEST_CASE("塗った色") {
	Fixture f;
	f.SetText("mm ii mm\r\n");
	f.finder.SetQuery({ "mm" });
	f.finder.Next(true);
	SetWindowPos(f.parent.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	const HDC screen = GetDC(nullptr);
	const auto color = [&](size_t position) {
		POINT point = { static_cast<LONG>(f.Ask(SCI_POINTXFROMPOSITION, 0, position)) + 2, static_cast<LONG>(f.Ask(SCI_TEXTHEIGHT)) - 2 };
		ClientToScreen(f.document.Window(), &point);
		return GetPixel(screen, point.x, point.y);
	};
	for (int i = 0; i < 40 && color(0) != Bgr(colors.currentMatch); i++) {
		f.Draw();		// 画面に出るまで、少しかかる
		Sleep(50);
	}
	CHECK(color(0) == Bgr(colors.currentMatch));
	CHECK(color(3) == Bgr(colors.currentLine));		// キー入力がなくても、今の行が分かる
	CHECK(color(6) == Bgr(colors.match));
	ReleaseDC(nullptr, screen);
}

TEST_CASE("タブを切り替える") {
	Fixture f;
	Document other(f.parent.hwnd);
	f.parent.documents.push_back(&other);
	other.Place({ 0, 0, 700, 500 });
	other.Send(SCI_APPENDTEXT, 5, reinterpret_cast<LPARAM>("x a x"));
	f.SetText("a a\r\na");
	f.finder.SetQuery({ "a" });
	f.Select(1, 6);
	f.finder.SetScope(true);
	f.finder.Next(true);
	CHECK(f.finder.Current() == Finder::Count{ 1, 2, true });
	CHECK(f.PaintedCurrent() == "2-3");

	f.finder.Attach(&other, true);
	CHECK(f.PaintedMatches() == "");
	CHECK(f.PaintedCurrent() == "");
	CHECK(f.finder.Current() == Finder::Count{ 0, 1, true });
	CHECK_FALSE(f.finder.Scoped());
	CHECK(other.Send(SCI_INDICATORVALUEAT, Document::matchIndicator, 2) == 1);
	f.Insert(0, "aaa");		// 今の本文でないものの変更は、関係ない
	CHECK(f.finder.Current() == Finder::Count{ 0, 1, true });
	CHECK(f.finder.Next(true).moved == Moved::Yes);
	CHECK(other.Send(SCI_GETSELECTIONSTART) == 2);
	CHECK(f.finder.Current() == Finder::Count{ 1, 1, true });

	// 選択範囲は、本文ごとに覚えている
	other.Send(SCI_SETSEL, 0, 3);
	REQUIRE(f.finder.SetScope(true));
	f.finder.Attach(&f.document, true);
	CHECK_FALSE(f.finder.Scoped());			// ほかの本文を見ている間に変わったので、忘れた
	f.finder.Attach(&other, true);
	CHECK(f.finder.Scoped());
	f.finder.Attach(&other, true);
	CHECK_FALSE(f.finder.Scoped());			// 同じ本文を渡すと、外れる
	CHECK(f.finder.SetScope(true));
	f.finder.Attach(&f.document, true);
	f.finder.Attach(&f.document, false);	// 帯を閉じると、ほかの本文のものも外れる
	f.finder.Attach(&other, true);
	CHECK_FALSE(f.finder.Scoped());
	f.finder.Next(true);

	// 同じ本文につなぎ直しても、今の一致は忘れず、その次へ進む
	f.finder.SetQuery(Regex("(?=x)"));
	CHECK(f.finder.Next(true).moved == Moved::Yes);
	CHECK(other.Send(SCI_GETCURRENTPOS) == 4);
	f.finder.Attach(&other, false);
	CHECK(f.finder.Next(true).moved == Moved::Wrapped);
	CHECK(other.Send(SCI_GETCURRENTPOS) == 0);
	f.finder.SetQuery({ "a" });
	CHECK(f.finder.Next(true).moved == Moved::Yes);
	f.finder.Attach(&f.document, true);
	CHECK(f.finder.Current().total == 6);
	CHECK(other.Send(SCI_INDICATORVALUEAT, Document::currentIndicator, 2) == 0);
	f.finder.Attach(nullptr, false);
}

TEST_CASE("移った先を見せる。置き換えても、読んでいた所を見失わない") {
	Fixture f;
	f.SetText(Lines(600));
	f.finder.SetQuery(Regex("^(31|301|400|401|599) "));
	const auto row = [&] { return static_cast<int>(f.Ask(SCI_VISIBLEFROMDOCLINE, f.Ask(SCI_LINEFROMPOSITION, f.Selection().start))) - static_cast<int>(f.Ask(SCI_GETFIRSTVISIBLELINE)); };
	const int rows = static_cast<int>(f.Ask(SCI_LINESONSCREEN));
	REQUIRE(rows > 10);
	size_t line = 0;
	for (const bool forward : { true, true, true, true, true, true, false, false, false }) {
		const size_t top = f.Ask(SCI_GETFIRSTVISIBLELINE);
		const size_t before = std::exchange(line, 0);
		REQUIRE(f.finder.Next(forward).moved != Moved::No);
		line = f.Ask(SCI_LINEFROMPOSITION, f.Selection().start);
		CAPTURE(line);
		CHECK(row() >= 2);		// お知らせの行に隠れない
		CHECK(row() < rows);
		if (std::max(line, before) - std::min(line, before) == 1) {
			CHECK(f.Ask(SCI_GETFIRSTVISIBLELINE) == top);	// 見えているなら、動かさない
		}
	}

	// 見えていても、端に近ければ、前後が読める所へ出す
	const size_t near300 = f.Ask(SCI_POSITIONFROMLINE, 300);
	for (const int above : { 0, 1, rows - 2, rows - 1 }) {
		CAPTURE(above);
		f.Select(near300 - 1, near300 - 1);
		f.Ask(SCI_SETFIRSTVISIBLELINE, static_cast<size_t>(300 - above));
		REQUIRE(f.finder.Next(true).moved == Moved::Yes);
		REQUIRE(f.Selection().start == near300);
		CHECK(row() >= 2);
		CHECK(row() < rows - 2);
	}

	// 折り返しの計算が終わっていなくても、描いた後に、窓の外へ押し出されない
	f.document.Place({ 0, 0, 300, 500 });
	std::string paragraphs;
	for (int i = 1; i <= 400; i++) {
		paragraphs += std::to_string(i) + " " + Repeat("現状の課題を共有し、対応方針を相談する。", 4) + "\r\n";
	}
	f.SetText(paragraphs);
	REQUIRE(f.finder.Next(true).moved == Moved::Yes);
	REQUIRE(f.finder.Next(true).moved == Moved::Yes);
	f.Draw();
	f.Draw();
	CHECK(row() >= 2);
	CHECK(row() < rows);
	f.document.Place({ 0, 0, 700, 500 });

	// 折り返しオフで、右に隠れた一致
	f.document.SetView({ 100, false, true });
	f.SetText(Repeat("あ", 500) + "x\r\nx");
	f.finder.SetQuery({ "x" });
	f.finder.Next(true);
	CHECK(f.Ask(SCI_GETXOFFSET) > 0);
	f.finder.Next(true);
	CHECK(f.Ask(SCI_GETXOFFSET) == 0);
	f.document.SetView({});

	// すべて置換。窓の上端の行番号と、カーソルのある所の文字を保つ
	const std::string body = Lines(600);
	for (const bool visible : { true, false }) {
		CAPTURE(visible);
		f.SetText(body);
		f.Ask(SCI_ENSUREVISIBLE, 599);
		const size_t caret = body.find(visible ? "305 " : "31 ") + 1;
		f.Select(caret + 1, caret);
		f.Ask(SCI_SETFIRSTVISIBLELINE, 300);
		f.finder.SetQuery({ "対象の" });
		CHECK(f.finder.ReplaceAll("長い長い文字").replaced == 300);
		CHECK(f.Ask(SCI_DOCLINEFROMVISIBLE, f.Ask(SCI_GETFIRSTVISIBLELINE)) == 300);
		CHECK(f.Text().substr(f.Ask(SCI_GETCURRENTPOS), 1) == body.substr(caret, 1));
		CHECK(f.Text().substr(f.Ask(SCI_GETANCHOR), 1) == body.substr(caret + 1, 1));
		CHECK(f.Ask(SCI_LINEFROMPOSITION, f.Ask(SCI_GETCURRENTPOS)) == (visible ? 304 : 30));
		f.finder.SetQuery(Regex(R"(^\d*[02468] .*\n)"));		// 1行おきに消す
		CHECK(f.finder.ReplaceAll("").replaced == 300);
		CHECK(f.Ask(SCI_GETLINECOUNT) == 301);
		CHECK(f.Text().substr(f.Ask(SCI_GETCURRENTPOS), 1) == body.substr(caret, 1));
	}
}

TEST_CASE("すべて置換で行の数が変わっても、見ていた所が残り、元に戻せば、前の見え方に戻る") {
	Fixture f;
	std::string lines, line, table;
	for (int i = 1; i <= 400; i++) {
		const std::string name = "[" + std::to_string(i) + "]";
		lines += name + " 記録\r\n\r\n";
		line += name + "{\"id\":" + std::to_string(i * 7) + ",\"name\":\"項目\"}, ";
		table += name + Repeat("あ,い,", 30) + "\r\n";
	}
	const struct {
		const char *name;
		const std::string &body;
		const char *text;
		const char *replacement;
	} kinds[] = {
		{ "空行を消す", lines, "^\\r\\n", "" },
		{ "行をつなぐ", lines, "\\r\\n", "," },
		{ "1行を、行に分ける", line, "\\}, ", "$0\\r\\n" },
		{ "カンマごとに改行する", table, ",", "\\r\\n" },
		{ "行の数は変わらない", table, "あ", "かきく" },
	};
	for (const auto &[name, body, text, replacement] : kinds) {
		for (const bool wrap : { true, false }) {
			CAPTURE(name);
			CAPTURE(wrap);
			f.document.SetView({ 100, wrap, true });
			f.SetText(body);
			f.Ask(SCI_ENSUREVISIBLE, f.Ask(SCI_GETLINECOUNT) - 1);
			f.finder.SetQuery(Regex(text));
			const size_t mark = body.find("[250]");
			const auto across = [&](size_t position) { return static_cast<int>(f.document.Send(SCI_POINTXFROMPOSITION, 0, static_cast<LPARAM>(position))); };
			f.document.SetTop(mark, 0);
			const int edge = across(0);		// 横にずらしていないときの、行の先頭
			if (across(mark) >= 700) {
				f.document.SetTop(mark, across(mark) - 200);		// 1つ前のものの途中が、左端に出る
			}
			const size_t caret = f.Ask(SCI_POSITIONFROMPOINT, 100, 0);
			f.Select(f.Ask(SCI_POSITIONAFTER, caret), caret);
			f.Update();
			const auto look = [&] {
				return std::vector<size_t>{ f.Ask(SCI_GETFIRSTVISIBLELINE), f.Ask(SCI_GETXOFFSET), f.Ask(SCI_GETANCHOR), f.Ask(SCI_GETCURRENTPOS) };
			};
			// 窓の上端の行の、左端と右端にあるものの番号
			const auto number = [&](size_t x) {
				const std::string now = f.Text();
				return std::stoi(now.substr(now.rfind('[', f.Ask(SCI_POSITIONFROMPOINT, x, 0)) + 1));
			};
			const std::vector<size_t> before = look();
			const int left = number(0);
			REQUIRE(left > 240);
			REQUIRE(left <= 250);
			REQUIRE(f.finder.ReplaceAll(replacement).replaced > 0);
			const std::vector<size_t> after = look();
			CHECK(number(0) <= left);
			CHECK(number(700) >= left);
			if (!wrap) {
				const int now = across(f.Text().find("[250]"));		// 左にも右にも外れず、行番号の下にも隠れていない
				CHECK(now >= edge);
				CHECK(now < 700);
			}
			f.Ask(SCI_UNDO);
			CHECK(f.Text() == body);
			CHECK(look() == before);
			f.Ask(SCI_REDO);
			CHECK(look() == after);

			// 別の変更を元に戻したときは、その場にとどまる
			f.Insert(0, "x");
			f.Select(5, 5);
			f.Ask(SCI_SETFIRSTVISIBLELINE, 0);
			f.Ask(SCI_UNDO);
			CHECK(f.Ask(SCI_GETFIRSTVISIBLELINE) == 0);
			f.Ask(SCI_UNDO);
			CHECK(look() == before);
			f.Insert(0, "x");
			f.Select(5, 5);
			f.Ask(SCI_SETFIRSTVISIBLELINE, 0);
			f.Ask(SCI_UNDO);
			CHECK(f.Ask(SCI_GETFIRSTVISIBLELINE) == 0);
		}
	}

	// 横にずらして見ていて、行の数が変わらなければ、横の位置も変わらない。窓の上端の行が短くて、左に外れていても
	f.finder.SetQuery({ "," });
	for (const size_t top : std::vector<size_t>{ 0, 1 }) {
		CAPTURE(top);
		f.document.SetView({ 100, false, true });
		f.SetText("見出し\r\n" + Repeat(Repeat("あ,い,", 60) + "\r\n", 40));
		f.Ask(SCI_SETFIRSTVISIBLELINE, top);
		f.Ask(SCI_SETXOFFSET, 500);
		CHECK(f.finder.ReplaceAll("、").replaced == 4800);
		CHECK(f.Ask(SCI_GETXOFFSET) == 500);
		f.Ask(SCI_UNDO);
		CHECK(f.Ask(SCI_GETXOFFSET) == 500);
		f.Ask(SCI_REDO);
		CHECK(f.Ask(SCI_GETXOFFSET) == 500);
		f.document.SetView({ 100, true, true });
		f.Ask(SCI_UNDO);
		CHECK(f.Ask(SCI_GETXOFFSET) == 0);		// 折り返すようにした後は、横にずらさない
	}

	// 折り返しの計算を待たない、とても長い本文でも、長い段落の途中を見ていれば、段落の先頭へ飛ばない
	f.SetText(Repeat("あ,い,", 5000) + "\r\n" + Repeat("う,\r\n", 200'000));
	f.Draw();
	f.Ask(SCI_SETFIRSTVISIBLELINE, 100);
	f.Draw();
	REQUIRE(f.Ask(SCI_GETFIRSTVISIBLELINE) == 100);
	REQUIRE(f.Ask(SCI_DOCLINEFROMVISIBLE, 100) == 0);
	CHECK(f.finder.ReplaceAll(".").replaced == 210'000);
	CHECK(f.Ask(SCI_GETFIRSTVISIBLELINE) == 100);
}

TEST_CASE("すべて置換を元に戻す前に、言葉か範囲を変えていたら、前の一致には戻らない") {
	Fixture f;
	const std::string body = "ab a\r\nab b\r\nab c";
	const auto replaceAll = [&] {
		f.SetText(body);
		f.finder.SetQuery({ "ab" });
		REQUIRE(f.finder.Next(true).moved == Moved::Yes);
		REQUIRE(f.finder.ReplaceAll("xy").replaced == 3);
	};
	replaceAll();
	f.Select(6, 12);
	REQUIRE(f.finder.SetScope(true));
	f.Ask(SCI_UNDO);
	CHECK(f.finder.Replace("-").replaced == 0);		// 範囲の外は、置き換えない
	CHECK(f.Selected() == "6-8");
	CHECK(f.finder.Replace("-").replaced == 1);
	CHECK(f.Text() == "ab a\r\n- b\r\nab c");

	f.finder.SetScope(false);
	replaceAll();
	f.finder.SetQuery({ "b" });
	f.Ask(SCI_UNDO);
	f.Update();
	CHECK(f.Selected() == "0-2");
	CHECK(f.PaintedCurrent() == "");
	CHECK(f.Settle() == Finder::Count{ 0, 4, true });
}

TEST_CASE("乱数で作った式と本文でも、数え方は1通り") {
	std::mt19937 random(20261225);
	const auto pick = [&](const std::vector<std::string> &items) { return items[random() % items.size()]; };
	const auto some = [&](const std::vector<std::string> &items, unsigned most) {
		std::string out;
		for (unsigned i = random() % (most + 1); i > 0; i--) {
			out += pick(items);
		}
		return out;
	};
	const std::vector<std::string> atoms = { "a", "b", "あ", ".", "[ab]", "[^a]", "\\s", "(a|b)", "(あ*)", "a*", "b+", "^", "$", "\\b", "(?=a)", "(?<=a)", "|", "\\n", "\\r\\n", "a?" };
	const std::vector<std::string> pieces = { "a", "b", "あ", " ", "a", "\r\n", "\r\n", "ab", "😀" };
	const std::vector<std::string> outputs = { "x", "$0", "a", "", "\\n", "b", "あ" };
	Fixture f;
	int used = 0;
	std::string wrong;		// 最初の違い。1つずつ CHECK すると遅い
	const auto same = [&](const char *what, bool ok) { wrong += ok || !wrong.empty() ? "" : what; };
	for (int i = 0; i < 10'000 && wrong.empty(); i++) {
		const std::string body = pick(pieces) + some(pieces, 13);
		std::string text = some(outputs, 2);
		Finder::Query query = { some(atoms, 4), random() % 2 == 0, random() % 8 == 0, random() % 5 != 0 };
		if (!query.regex) {
			query.text = pick({ "a", "ab", "あ", "aa", "B", "a " });
			query.word = false;
		}
		CAPTURE(query.text);
		CAPTURE(query.regex);
		CAPTURE(query.word);
		CAPTURE(body);
		CAPTURE(text);
		f.SetText(body);
		f.finder.Attach(&f.document, i % 2 == 0);
		f.finder.SetQuery({});
		f.finder.SetQuery(query);
		if (query.text.empty() || !f.finder.Error().empty()) {
			continue;
		}
		used++;
		// 行の途中を含む範囲
		std::vector<Match> ranges;
		if (random() % 3 == 0) {
			size_t start = f.Ask(SCI_POSITIONBEFORE, random() % body.size() + 1);
			size_t end = f.Ask(SCI_POSITIONAFTER, start + random() % (body.size() - start));
			f.Select(start, end);
			if (f.finder.SetScope(true)) {
				ranges.push_back({ start, end });
			}
		}
		const std::vector<Match> matches = Expected(body, query, ranges);
		CAPTURE(Show(ranges));
		CAPTURE(Show(matches));
		if (i % 2 == 0) {
			f.finder.Tick();
			same("件数", f.finder.Current().total == matches.size());
			std::vector<Match> painted;
			for (const Match &match : matches) {
				if (match.start < match.end && !painted.empty() && painted.back().end == match.start) {
					painted.back().end = match.end;
				} else if (match.start < match.end) {
					painted.push_back(match);
				}
			}
			same("塗り", f.PaintedMatches() == Show(painted));
			if (ranges.empty() && (!query.regex || query.text.find("\\n") == std::string::npos)) {
				// 編集した直後は、見えている所だけを調べて塗る
				f.SetText(body);
				f.Update();
				same("数える前の塗り", f.PaintedMatches() == Show(painted));
			}
		}

		// 次へ、前へで、同じ一致を順に回る
		for (const bool forward : { true, false }) {
			const size_t edge = forward ? 0 : body.size();
			f.Click(edge);
			for (size_t n = 0; n < matches.size(); n++) {
				const Match &want = forward ? matches[n] : matches[matches.size() - 1 - n];
				const Moved moved = f.finder.Next(forward).moved;
				// 端にカーソルを置いて前へ進むと、本文の終わりで始まる一致は、最後に回る
				if (!forward && matches.back().start == body.size()) {
					break;
				}
				same(forward ? "次へ回る" : "前へ回る", moved == Moved::Yes && f.Selection() == want);
			}
			if (matches.empty()) {
				same("見つからない", f.finder.Next(forward).moved == Moved::No);
			}
		}
		// どこからでも、すぐ後か前の一致へ
		const size_t caret = f.Ask(SCI_POSITIONBEFORE, random() % (body.size() + 1) + 1);
		const auto after = std::lower_bound(matches.begin(), matches.end(), Match{ caret, caret });
		if (!matches.empty()) {
			f.Click(caret);
			same("途中から次へ", f.finder.Next(true).moved == (after == matches.end() ? Moved::Wrapped : Moved::Yes));
			same("途中から次への行き先", f.Selection() == (after == matches.end() ? matches.front() : *after));
			f.Click(caret);
			same("途中から前へ", f.finder.Next(false).moved == (after == matches.begin() ? Moved::Wrapped : Moved::Yes));
			same("途中から前への行き先", f.Selection() == (after == matches.begin() ? matches.back() : *std::prev(after)));
		}

		// 「置換」の繰り返しは、「すべて置換」と同じになる。前を見る式は、置き換えた後の文字を見てしまうので、除く
		bool looksBack = query.word || query.text.find("(?<=") != std::string::npos || query.text.find("\\b") != std::string::npos;
		for (size_t n = 1; n < matches.size() && query.text.find('^') != std::string::npos; n++) {
			looksBack = looksBack || matches[n].start == matches[n - 1].end;
		}
		// 本文か範囲の終わりが行の先頭になると、その行は入らなくなり、そこでの長さ0の一致は消える
		const bool vanishes = matches.size() > 1 && matches[matches.size() - 2].end == (ranges.empty() ? body.size() : ranges[0].end) && (text.empty() || text.ends_with("\\n"));
		f.Select(0, 0);
		const Finder::Result all = f.finder.ReplaceAll(text);
		if (!all.error.empty()) {
			continue;
		}
		same("すべて置換の件数", all.replaced == static_cast<int>(matches.size()));
		const std::string replaced = f.Text();
		if (f.Ask(SCI_CANUNDO)) {
			f.Ask(SCI_UNDO);
		}
		same("元に戻す", f.Text() == body);
		same("未保存の印", !f.document.Modified());
		if (!looksBack && !vanishes) {
			f.Click(0);
			int count = 0;
			Finder::Result result = f.finder.Next(true);
			while (result.moved == Moved::Yes && count < 100) {
				result = f.finder.Replace(text);
				count += result.replaced;
			}
			same("置換の件数", count == static_cast<int>(matches.size()));
			CAPTURE(count);
			CAPTURE(f.Text());
			CAPTURE(replaced);
			same("置換の結果", f.Text() == replaced);
			CHECK(wrong == "");
		}
		CHECK(wrong == "");
	}
	CHECK(used > 5000);
}

TEST_CASE("重い式で固まらない") {
	Fixture f;
	f.document.SetView({ 100, false, true });
	const std::string heavy = "式が重すぎるため止めました";
	const std::string line = std::string(60, 'a') + "b\r\n";
	f.SetText(Repeat(line, 2000));
	const std::string body = f.Text();
	std::printf("重い式を入れる：%.0f ms\n", Taken([&] { f.finder.SetQuery(Regex("(a+)+$")); }));
	f.Settle();
	CHECK(f.finder.Error() == heavy);
	CHECK(f.PaintedMatches() == "");
	CHECK_FALSE(KillTimer(f.parent.hwnd, Finder::timer));
	CHECK(Taken([&] { CHECK(f.finder.Seek() == Moved::No); }) < 2000);
	CHECK(Taken([&] { CHECK(f.finder.Next(true).error == heavy); }) < 4000);
	CHECK(Taken([&] { CHECK(f.finder.Next(false).error == heavy); }) < 4000);
	CHECK(Taken([&] { CHECK(f.finder.ReplaceAll("x").error == heavy); }) < 4000);
	CHECK(f.Text() == body);
	CHECK_FALSE(f.document.Modified());
	CHECK(f.Selected() == "0-0");
	f.finder.SetQuery({ "b" });
	CHECK(f.finder.Error() == "");
	CHECK(f.Settle().total == 2000);

	// 上限にはかからないが、行の数だけ重なる
	std::string lines;
	for (int i = 0; i < 20000; i++) {
		lines += std::string(24, 'a') + "!\r\n";
	}
	f.SetText(lines);
	f.finder.SetQuery({});
	const Finder::Query slow = Regex("(a|aa)+$");
	double worst = Taken([&] { f.finder.SetQuery(slow); });
	for (int i = 0; i < 20 && f.finder.Error().empty(); i++) {
		worst = std::max(worst, Taken([&] { f.finder.Tick(); }));
	}
	CHECK(worst < 1000);
	const double seek = Taken([&] { CHECK(f.finder.Seek() == Moved::No); });
	const double next = Taken([&] { CHECK(f.finder.Next(true).error == heavy); });
	std::printf("行の数だけ重なる式：1回の Tick は長くて %.0f ms、Seek %.0f ms、次へ %.0f ms\n", worst, seek, next);
	CHECK(seek < 1500);
	CHECK(next < 4000);
}

TEST_CASE("メモリーが足りなくても、本文を失わない") {
	Fixture f;
	const std::string body = Repeat("ab\r\n", 100'000);
	f.document.SetView({ 100, false, true });
	f.SetText(body);
	f.finder.Attach(&f.document, false);
	f.finder.SetQuery(Regex(R"(b\n)"));
	for (const size_t limit : std::vector<size_t>{ 100'000, 200'000, 300'000, 390'000 }) {
		CAPTURE(limit);
		refusedSize = limit;
		const Finder::Result all = f.finder.ReplaceAll("xyzxyzxyz\\n");
		refusedSize = SIZE_MAX;
		CHECK(all.error == "メモリーが足りないため止めました");
		CHECK(all.replaced == 0);
		CHECK((f.Text() == body));
	}
	CHECK(f.finder.ReplaceAll("c\\n").replaced == 100'000);
	CHECK((f.Text() == Repeat("ac\r\n", 100'000)));

	// 結果は作れたが、本文に入れる場所を取れない
	const std::string rest(4'000'000, ' ');
	f.SetText("\r\n" + rest + "\r\n" + Repeat("a", 100));
	f.Insert(0, "b");
	const std::string text = f.Text();
	f.finder.SetQuery(Regex("a"));
	f.finder.Next(true);
	const std::string wide(10'000, 'x');
	refusedSize = 3'000'000;
	const Finder::Result all = f.finder.ReplaceAll(wide);
	refusedSize = SIZE_MAX;
	CHECK(all.error == "メモリーが足りないため止めました");
	CHECK((f.Text() == text));
	CHECK(f.Selected() == "4000005-4000006");
	CHECK(f.finder.ReplaceAll(wide).replaced == 100);
	f.Ask(SCI_UNDO);
	CHECK((f.Text() == text));

	// 何度も置き換えて長くなった、元に戻す履歴の場所を取れない
	const std::string source = Repeat("abcdefg,\r\n", 20'000);
	const auto prepare = [&] {
		f.finder.SetScope(false);
		f.SetText(source);
		for (const char *const comma : { ",", ";", ",", ";", ",", ";" }) {
			f.finder.SetQuery({ comma });
			REQUIRE(f.finder.ReplaceAll(comma[0] == ',' ? ";" : ",").replaced == 20'000);
		}
		f.Select(0, 100'000);
		f.finder.SetScope(true);
		f.Select(3, 5);
		f.finder.SetQuery({ "," });
		return static_cast<int>(f.Ask(SCI_GETUNDOACTIONS));
	};
	const int actions = prepare();
	refusedSize = 4'000'000;
	CHECK(f.finder.ReplaceAll("::").error == "メモリーが足りないため止めました");
	refusedSize = SIZE_MAX;
	CHECK((f.Text() == source));
	CHECK(static_cast<int>(f.Ask(SCI_GETUNDOACTIONS)) == actions);

	// 大きな場所を取る、どの1回で足りなくなっても、本文は元のままで、続けて書ける
	int stopped = 0;
	for (refusedTurn = 1;; refusedTurn++) {
		CAPTURE(refusedTurn);
		prepare();
		turn = 0;
		refusedSize = 100'000;
		const std::string error = f.finder.ReplaceAll("::").error;
		refusedSize = SIZE_MAX;
		if (turn < refusedTurn) {
			CHECK(error == "");
			break;
		}
		CHECK(error == "メモリーが足りないため止めました");
		CHECK((f.Text() == source));
		CHECK(f.Selected() == "3-5");
		CHECK(f.finder.Scoped());
		CHECK(f.document.Modified());
		f.Insert(0, "x");
		CHECK((f.Text() == "x" + source));
		stopped++;
	}
	refusedTurn = 0;
	CHECK(stopped > 3);
}

TEST_CASE("10MBの速さ") {
	Fixture f;
	if (OnWine()) {
		f.document.SetView({ 100, false, true });	// WineのDirectWriteは何十倍も遅く、折り返すと終わらない
	}
	std::string body;
	std::mt19937 random(1);
	for (int i = 1; body.size() < 10'000'000; i++) {
		body += "2026/12/" + std::to_string(10 + i % 20) + " [INFO] request " + std::to_string(random()) + " from " + std::to_string(i) + ", finished in " + std::to_string(random() % 977) + " ms \r\n";
	}
	struct Item {
		Finder::Query query;
		const char *text;
	};
	f.SetText(body);
	f.Draw();
	for (const Item &item : { Item{ { "request" }, "要求" }, Item{ { "2", true }, "二" }, Item{ { "ms" }, "" }, Item{ Regex("^"), "・" }, Item{ Regex(R"((\d{4})/(\d\d)/(\d\d))"), "$1-$2-$3" },
			Item{ { R"(\s+$)", false, false, true }, "" }, Item{ { "[^,]+", false, false, true }, "\"$0\"" }, Item{ { R"(\r\n)", false, false, true }, "," }, Item{ { "ない" }, "" }, Item{ { "ない", false, false, true }, "" } }) {
		CAPTURE(item.query.text);
		f.finder.SetQuery({});
		f.Select(0, 0);
		double longest = Taken([&] { f.finder.SetQuery(item.query); });
		double total = longest;
		const double seek = Taken([&] { f.finder.Seek(); });
		const double early = Taken([&] { f.finder.Next(false); });	// 数え終わる前。末尾へ
		int ticks = 0;
		while (!f.finder.Current().finished && f.finder.Current().total < Finder::countLimit) {
			const double each = Taken([&] { f.finder.Tick(); });
			longest = std::max(longest, each);
			total += each;
			ticks++;
		}
		const size_t count = f.finder.Current().total;
		double next = 0;
		for (int i = 0; i < 6; i++) {
			next = std::max(next, Taken([&] { f.finder.Next(i % 4 < 2); }));
		}
		f.Ask(SCI_SETFIRSTVISIBLELINE, 1000);
		const double scroll = Taken([&] { f.Draw(); });
		if (OnWine()) {
			f.Ask(SCI_SETFIRSTVISIBLELINE, 0);	// 行をつないだ後に途中を出すには、10MBの1行の幅を測る。WineのDirectWriteでは1分近くかかる
		}
		int replaced = 0;
		const double all = Taken([&] { replaced = f.finder.ReplaceAll(item.text).replaced; });
		CHECK(replaced >= static_cast<int>(count));
		const double undo = f.Ask(SCI_CANUNDO) ? Taken([&] { f.Ask(SCI_UNDO); }) : 0;
		CHECK((f.Text() == body));
		f.Ask(SCI_EMPTYUNDOBUFFER);
		std::printf("%s（%d件）：すべて置換 %.0f、元に戻す %.0f、数え終わるまで %.0f（%d回、長くて %.0f）、Seek %.1f、数え終わる前の「前へ」 %.1f、「次へ」「前へ」 %.1f、描き直し %.0f ms\n",
			item.query.text.c_str(), replaced, all, undo, total, ticks + 1, longest, seek, early, next, scroll);
		if (!OnWine()) {
			CHECK(all < 1000);
			CHECK(longest < 300);		// ふだんは10前後。込み合った環境では、60ほどになることがある
		}
	}
}

TEST_CASE("1行1MBの速さ") {
	Fixture f;
	std::string body;
	const size_t size = OnWine() ? 100'000 : 1'000'000;		// WineのDirectWriteは何十倍も遅い
	for (int i = 0; body.size() < size; i++) {
		body += "{\"id\":" + std::to_string(i) + ",\"name\":\"山田\"},";
	}
	if (OnWine()) {
		f.document.SetView({ 100, false, true });
	}
	f.SetText(body + "\r\n" + body);
	f.Draw();
	const double plain = Taken([&] { f.Draw(); });
	for (const Finder::Query &query : { Finder::Query{ "\"" }, Regex(R"(\d+)"), Regex("ない") }) {
		CAPTURE(query.text);
		const double set = Taken([&] { f.finder.SetQuery(query); });
		double tick = 0;
		while (!f.finder.Current().finished) {
			tick = std::max(tick, Taken([&] { f.finder.Tick(); }));
		}
		const double next = Taken([&] { f.finder.Next(true); });
		const double draw = Taken([&] { f.Draw(); });
		const double back = Taken([&] { f.finder.Next(false); f.finder.Next(false); });
		const double drawAgain = Taken([&] { f.Draw(); });
		f.Insert(size / 2, "x");
		const double edit = Taken([&] { f.Draw(); });
		f.Settle();
		std::printf("%s：入れる %.0f、Tick は長くて %.0f、次へ %.0f、描き直し %.0f、前へ2回 %.0f、描き直し %.0f、1文字入れて描き直し %.0f ms（検索なしの描き直し %.0f）\n",
			query.text.c_str(), set, tick, next, draw, back, drawAgain, edit, plain);
		std::fflush(stdout);
		CHECK(f.Painted(Document::matchIndicator).size() < 5000);		// 長い行の、見えない所まで塗らない
	}
}

int main(int count, char **arguments) {
	SetConsoleOutputCP(CP_UTF8);
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	root = std::filesystem::temp_directory_path() / (L"finder_test " + std::to_wstring(GetCurrentProcessId()));
	std::filesystem::create_directories(root);

	doctest::Context context(count, arguments);
	const int result = context.run();

	std::error_code ignored;
	std::filesystem::remove_all(root, ignored);
	Scintilla_ReleaseResources();
	OleUninitialize();
	return result;
}
