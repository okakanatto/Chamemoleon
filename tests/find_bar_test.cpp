// 検索と置換の帯と、その入力欄を本物の窓で動かし、押したときとキーの動きを確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "app/FindBar.hpp"
#include "app/Input.hpp"
#include "app/Notice.hpp"
#include "app/Paint.hpp"
#include "core/FindLayout.hpp"

#include <Scintilla.h>
#include <ole2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Action = FindBar::Action;
using Actions = std::vector<Action>;

// 本体の代わりの窓
struct Parent {
	Parent() {
		WNDCLASSW windowClass = {};
		windowClass.lpfnWndProc = Procedure;
		windowClass.hInstance = GetModuleHandleW(nullptr);
		windowClass.lpszClassName = L"FindBarTest";
		RegisterClassW(&windowClass);
		hwnd = CreateWindowExW(0, L"FindBarTest", L"", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 10, 10, nullptr, nullptr, windowClass.hInstance, nullptr);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	}
	~Parent() {
		DestroyWindow(hwnd);
	}
	RECT Resize(int width) const {
		const RECT area = { 0, 0, Scale(hwnd, width), Scale(hwnd, 300) };
		SetWindowPos(hwnd, nullptr, 0, 0, area.right, area.bottom, SWP_NOZORDER | SWP_NOMOVE);
		return area;
	}
	static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
		if (auto *const self = reinterpret_cast<Parent *>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
			if (message == WM_NOTIFY && self->input) {
				self->input->Notify(*reinterpret_cast<const SCNotification *>(lParam));
				return 0;
			}
			self->wheels += message == WM_MOUSEWHEEL ? 1 : 0;
			self->menus += message == WM_CONTEXTMENU ? 1 : 0;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	HWND hwnd = nullptr;
	Input *input = nullptr;		// 帯に入れず、入力欄だけを調べるとき
	int wheels = 0;
	int menus = 0;
};

// 窓とその中の部品に届いた、WM_TIMER の数を返す
int Pump(HWND window, DWORD milliseconds) {
	int timers = 0;
	const ULONGLONG end = GetTickCount64() + milliseconds;
	do {
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			if (message.message == WM_TIMER && (message.hwnd == window || IsChild(window, message.hwnd))) {
				timers++;
			}
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
		Sleep(5);
	} while (GetTickCount64() < end);
	return timers;
}

void Modifiers(bool ctrl, bool shift) {
	BYTE state[256] = {};
	state[VK_CONTROL] = ctrl ? 0x80 : 0;
	state[VK_SHIFT] = shift ? 0x80 : 0;
	SetKeyboardState(state);
}

// キーを押して離す。文字の知らせも、キーボードから打ったときと同じように、押した窓へ送る
void Key(int key, bool ctrl = false, bool shift = false) {
	constexpr LPARAM extended = 1 << 24;	// 矢印のキー。付けないと、テンキーとみなされる
	const LPARAM flags = 1 | (key >= VK_PRIOR && key <= VK_DELETE ? extended : 0);
	const HWND window = GetFocus();
	Modifiers(ctrl, shift);
	SendMessageW(window, WM_KEYDOWN, static_cast<WPARAM>(key), flags);
	if (ctrl && key >= 'A' && key <= 'Z') {
		SendMessageW(window, WM_CHAR, static_cast<WPARAM>(key - 'A' + 1), 1);
	} else if (key == VK_RETURN || key == VK_TAB || key == VK_ESCAPE || key == VK_SPACE) {
		SendMessageW(window, WM_CHAR, static_cast<WPARAM>(key), 1);
	}
	Modifiers(false, false);
	SendMessageW(GetFocus(), WM_KEYUP, static_cast<WPARAM>(key), flags | static_cast<LPARAM>(0xC0000000));
}

void Type(const wchar_t *text) {
	for (; *text; text++) {
		SendMessageW(GetFocus(), WM_CHAR, *text, 1);
	}
}

void SetClipboard(const std::wstring &text, const wchar_t *mark = nullptr) {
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
	if (mark) {
		SetClipboardData(RegisterClipboardFormatW(mark), GlobalAlloc(GMEM_MOVEABLE, 1));
	}
	CloseClipboard();
}

RECT AreaOf(HWND window) {
	RECT area = {};
	GetWindowRect(window, &area);
	MapWindowPoints(nullptr, GetParent(window), reinterpret_cast<POINT *>(&area), 2);
	return area;
}

COLORREF Pixel(HWND window, float x, float y) {
	UpdateWindow(window);
	const HDC dc = GetDC(window);
	const float scale = static_cast<float>(GetDpiForWindow(window)) / 96;
	const COLORREF color = GetPixel(dc, static_cast<int>(x * scale), static_cast<int>(y * scale));
	ReleaseDC(window, dc);
	return color;
}

struct Fixture {
	Parent parent;
	const Painter painter;
	FindBar bar{ parent.hwnd, painter };
	HWND panel = FindWindowExW(parent.hwnd, bar.Window(), nullptr, nullptr);
	HWND search = FindWindowExW(bar.Window(), nullptr, L"Scintilla", nullptr);
	HWND replacement = FindWindowExW(bar.Window(), search, L"Scintilla", nullptr);
	RECT area = {};
	FindLayout layout;
	Actions actions;
	std::vector<std::wstring> tips;
	int changes = 0;
	int replacementChanges = 0;

	explicit Fixture(int width, bool replace = true) {
		REQUIRE(painter.Ready());
		REQUIRE(bar.Window());
		REQUIRE(panel);
		REQUIRE(replacement);
		bar.onAction = [this](Action action) { actions.push_back(action); };
		bar.onChange = [this] { changes++; };
		bar.onReplacementChange = [this] { replacementChanges++; };
		bar.onTip = [this](const std::wstring &text) { tips.push_back(text); };
		SetFocus(parent.hwnd);
		bar.Open(replace);
		Resize(width);
	}
	void Resize(int width) {
		area = parent.Resize(width);
		bar.SetArea(area);
		layout.Arrange(static_cast<float>(width));
	}
	// 真ん中を押して離す
	void Click(HWND window, const FindLayout::Area &button) const {
		const LPARAM at = Middle(button);
		SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, at);
		SendMessageW(window, WM_LBUTTONUP, 0, at);
	}
	void Click(const FindLayout::Area &button) const {
		Click(bar.Window(), button);
	}
	LPARAM Middle(const FindLayout::Area &button) const {
		return MAKELPARAM(Scale(bar.Window(), static_cast<int>((button.left + button.right) / 2)), Scale(bar.Window(), static_cast<int>((button.top + button.bottom) / 2)));
	}
	// 条件の面の中の、左上から数えたボタン
	void ClickPanel(size_t index) const {
		RECT client = {};
		GetClientRect(panel, &client);
		const auto buttons = painter.Buttons({ L"大小区別", L"単語", L"正規表現", L"選択範囲" }, { 10, 8, Unscale(panel, client.right) - 10, 0 }, 28, 8);
		const D2D1_RECT_F &each = buttons[index];
		Click(panel, { each.left, each.top, each.right, each.bottom });
	}
	bool PanelOpen() const {
		return IsWindowVisible(panel) != FALSE;
	}
	bool Translate(HWND window, UINT message, WPARAM wParam = 0, LPARAM lParam = 0) {
		MSG value = {};
		value.hwnd = window;
		value.message = message;
		value.wParam = wParam;
		value.lParam = lParam;
		return bar.Translate(value);
	}
};

struct InputFixture {
	Parent parent;
	Input input{ parent.hwnd };
	int changes = 0;

	InputFixture() {
		REQUIRE(input.Window());
		parent.input = &input;
		input.onChange = [this] { changes++; };
		parent.Resize(300);
		input.Place({ 0, 0, Scale(parent.hwnd, 100), Scale(parent.hwnd, 26) });
		SetFocus(input.Window());
		REQUIRE(input.Focused());
	}
	LRESULT Send(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const {
		return SendMessageW(input.Window(), message, wParam, lParam);
	}
};

}

TEST_CASE("入力欄に、改行は入らない。タブは、貼り付けたときだけ入る") {
	InputFixture fixture;
	Input &input = fixture.input;
	input.SetText("一行目\r\n二行目");
	CHECK(input.Text() == "一行目");
	input.SetText("\n二行目");
	CHECK(input.Text().empty());
	input.SetText("a\rb");
	CHECK(input.Text() == "a");

	input.SetText("");
	Type(L"x");
	Key(VK_RETURN);
	Key(VK_RETURN, true);
	Key(VK_RETURN, false, true);
	Key(VK_TAB);
	Key(VK_TAB, false, true);
	Type(L"y");
	CHECK(input.Text() == "xy");

	SetClipboard(L"貼り\t付け\r\n次の行");
	Key('V', true);
	CHECK(input.Text() == "xy貼り\t付け");
	Key('A', true);
	Key(VK_INSERT, false, true);
	CHECK(input.Text() == "貼り\t付け");
	SetClipboard(L"\r\n次の行");
	Key('A', true);
	Key('V', true);
	CHECK(input.Text() == "貼り\t付け");
}

TEST_CASE("矩形や行ごとに写したものも、最初の行だけを、カーソルの所に貼り付ける") {
	InputFixture fixture;
	for (const wchar_t *const mark : { L"MSDEVColumnSelect", L"MSDEVLineSelect" }) {
		fixture.input.SetText("ab");
		Key(VK_LEFT);
		SetClipboard(L"1\r\n2\r\n3\r\n", mark);
		Key('V', true);
		CHECK(fixture.input.Text() == "a1b");
	}
}

TEST_CASE("入力欄の中で、元に戻す、切り貼り、すべて選択が効く") {
	InputFixture fixture;
	Input &input = fixture.input;
	SetClipboard(L"前の中身");
	Type(L"会議");
	Key('A', true);
	Key('C', true);
	Key(VK_END);
	Key('V', true);
	CHECK(input.Text() == "会議会議");
	Key('Z', true);
	CHECK(input.Text() == "会議");
	Key('Y', true);
	CHECK(input.Text() == "会議会議");
	Key('Z', true);
	Key('Z', true, true);
	CHECK(input.Text() == "会議会議");
	Key('A', true);
	Key('X', true);
	CHECK(input.Text().empty());
	Key('V', true);
	CHECK(input.Text() == "会議会議");

	// 使わないキーで、中身が変わったり、目に見えない文字が入ったりしない
	Key('A', true);
	for (int key = 'A'; key <= 'Z'; key++) {
		if (!std::strchr("AVXYZ", key)) {
			Key(key, true);
		}
		if (key != 'Z') {
			Key(key, true, true);
		}
	}
	Key(VK_INSERT);
	Key(VK_HOME);
	Type(L"X");
	CHECK(input.Text() == "X会議会議");

	input.SetText("別の言葉");
	Key('Z', true);
	CHECK(input.Text() == "別の言葉");
}

TEST_CASE("中身が変わったことを、1回の操作で1回だけ知らせる") {
	InputFixture fixture;
	fixture.input.SetText("会議");
	CHECK(fixture.changes == 0);
	Key('A', true);
	Key(VK_LEFT);
	CHECK(fixture.changes == 0);
	Key('A', true);
	Type(L"x");		// 選んだ所を消して、入れる
	CHECK(fixture.input.Text() == "x");
	CHECK(fixture.changes == 1);
	Key(VK_BACK);
	CHECK(fixture.changes == 2);
	Key(VK_BACK);
	CHECK(fixture.changes == 2);
	SetClipboard(L"貼り付け");
	Key('V', true);
	CHECK(fixture.changes == 3);

	// 知らせの中で、書き換えてもよい
	fixture.input.onChange = [&] { fixture.input.SetText("直した"); };
	Type(L"y");
	CHECK(fixture.input.Text() == "直した");
}

TEST_CASE("変換している間は知らせず、終わったら1回だけ知らせる") {
	InputFixture fixture;
	fixture.Send(WM_IME_STARTCOMPOSITION);
	Type(L"かいぎ");
	CHECK(fixture.changes == 0);
	fixture.Send(WM_IME_ENDCOMPOSITION);
	CHECK(fixture.changes == 1);
	fixture.Send(WM_IME_STARTCOMPOSITION);
	fixture.Send(WM_IME_ENDCOMPOSITION);
	CHECK(fixture.changes == 1);
}

TEST_CASE("変換に使われたキーと、Ctrlと一緒のキーは渡さない") {
	InputFixture fixture;
	std::vector<WPARAM> keys;
	std::vector<bool> shifts;
	fixture.input.onKey = [&](WPARAM key, LPARAM) {
		keys.push_back(key);
		shifts.push_back(GetKeyState(VK_SHIFT) < 0);
		return key == VK_LEFT;
	};
	SendMessageW(fixture.input.Window(), WM_KEYDOWN, VK_PROCESSKEY, 1);
	Key(VK_UP, true);
	CHECK(keys.empty());
	Key(VK_RETURN, false, true);
	Key(VK_ESCAPE);
	Key(VK_UP);
	CHECK(keys == std::vector<WPARAM>{ VK_RETURN, VK_ESCAPE, VK_UP });
	CHECK(shifts == std::vector<bool>{ true, false, false });

	// 使ったキーは、欄の中では効かない
	fixture.input.SetText("ab");
	Key(VK_LEFT);
	Type(L"c");
	CHECK(fixture.input.Text() == "abc");
}

TEST_CASE("ホイールは本体へ渡し、入力欄の文字の大きさは変えない。右クリックのメニューは出さない") {
	InputFixture fixture;
	const LRESULT height = fixture.Send(SCI_TEXTHEIGHT);
	fixture.Send(WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, WHEEL_DELTA));
	fixture.Send(WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA));
	Key(VK_ADD, true);
	CHECK(fixture.parent.wheels == 2);
	CHECK(fixture.Send(SCI_GETZOOM) == 0);
	CHECK(fixture.Send(SCI_TEXTHEIGHT) == height);
	fixture.Send(WM_CONTEXTMENU, reinterpret_cast<WPARAM>(fixture.input.Window()), -1);
	CHECK(fixture.parent.menus == 0);
}

TEST_CASE("長い言葉は横に流れ、カーソルが見え、右に無駄な空きを残さない") {
	InputFixture fixture;
	Input &input = fixture.input;
	const auto caret = [&] { return fixture.Send(SCI_POINTXFROMPOSITION, 0, fixture.Send(SCI_GETCURRENTPOS)); };
	const LRESULT width = Scale(fixture.parent.hwnd, 100);
	Type(L"0123456789012345678901234567890123456789");
	CHECK(fixture.Send(SCI_GETXOFFSET) > 0);
	CHECK(caret() < width);
	CHECK(caret() > width / 2);
	Key(VK_HOME);
	CHECK(caret() == 0);
	Key(VK_END);

	// 1文字ずつ消しても、残りの文字が左に隠れたままにならない
	for (int rest = 39; rest > 0; rest--) {
		Key(VK_BACK);
		INFO(rest);
		CHECK(caret() < width);
		CHECK((fixture.Send(SCI_GETXOFFSET) == 0 || caret() >= width - 3));
	}

	// 狭めても、広げても、同じ
	Type(L"1234567890");
	input.Place({ 0, 0, Scale(fixture.parent.hwnd, 40), Scale(fixture.parent.hwnd, 26) });
	CHECK(caret() < Scale(fixture.parent.hwnd, 40));
	CHECK(fixture.Send(SCI_GETXOFFSET) > 0);
	input.Place({ 0, 0, Scale(fixture.parent.hwnd, 200), Scale(fixture.parent.hwnd, 26) });
	CHECK(fixture.Send(SCI_GETXOFFSET) == 0);

	// すべて選ぶと、先頭が見える
	Type(L"0123456789012345678901234567890123456789");
	input.SelectAll();
	CHECK(fixture.Send(SCI_GETXOFFSET) == 0);
	Type(L"x");
	CHECK(input.Text() == "x");
}

TEST_CASE("帯の部品は、どの幅でも見切れず、件数と入力欄が重ならない") {
	Fixture fixture(240);
	const HWND bar = fixture.bar.Window();
	fixture.bar.SetSearch("とても長い検索の言葉を入れて、入力欄からはみ出すようにしたもの");
	for (int width = 240; width <= 2000; width += width < 700 ? 20 : 260) {
		INFO("幅", width);
		fixture.bar.SetCount(L"", false);
		fixture.Resize(width);
		const RECT area = AreaOf(bar);
		CHECK(area.right == fixture.area.right);
		CHECK(area.bottom == Scale(bar, FindBar::tall));
		const RECT empty = AreaOf(fixture.search);
		const RECT below = AreaOf(fixture.replacement);
		CHECK(std::abs(static_cast<float>(empty.left) - static_cast<float>(Scale(bar, 14))) <= 1);
		CHECK(std::abs(Unscale(bar, empty.right) - (fixture.layout.search.right - 8)) <= 1);
		CHECK(std::abs(Unscale(bar, below.right) - (fixture.layout.replacement.right - 8)) <= 1);
		CHECK(below.right < area.right);
		CHECK(below.bottom < area.bottom);
		for (const wchar_t *const count : { L"誤り", L"3/12", L"12/345", L"12345/1000000" }) {
			fixture.bar.SetCount(count, false);
			const RECT with = AreaOf(fixture.search);
			CHECK(with.left == empty.left);
			CHECK(Unscale(bar, with.right - with.left) >= 23);
			// 入りきらなければ、件数を出さない
			const float left = fixture.layout.search.right - 8 - fixture.painter.Width(count);
			CHECK((with.right == empty.right || Unscale(bar, with.right) < left - 5));
			CHECK((width < 300 || with.right < empty.right));
		}
		fixture.actions.clear();
		fixture.Click(fixture.layout.next);
		fixture.Click(fixture.layout.close);
		CHECK(fixture.actions == Actions{ Action::Next, Action::Close });
	}
}

TEST_CASE("帯の高さは、1段が36、置換つきが68。閉じれば0") {
	Fixture fixture(720, false);
	const HWND bar = fixture.bar.Window();
	CHECK(fixture.bar.Height() == 36);
	CHECK(AreaOf(bar).bottom == Scale(bar, 36));
	CHECK_FALSE(IsWindowVisible(fixture.replacement));
	fixture.bar.Open(true);
	CHECK(fixture.bar.Height() == 68);
	CHECK(AreaOf(bar).bottom == Scale(bar, 68));
	CHECK(IsWindowVisible(fixture.replacement));
	fixture.bar.Close();
	CHECK(fixture.bar.Height() == 0);
	CHECK_FALSE(IsWindowVisible(bar));
	fixture.bar.Open(false);
	fixture.bar.SetArea({});
	CHECK_FALSE(IsWindowVisible(bar));
}

TEST_CASE("本文にいるときに、ボタンをマウスで押すと、検索の欄へ移る。続けて押したEnterが、本文に効かない") {
	Fixture fixture(720);
	const FindLayout &layout = fixture.layout;
	const auto click = [&](const FindLayout::Area &button, HWND from) {
		SetFocus(from);
		fixture.Click(button);
		return GetFocus();
	};
	const HWND body = fixture.parent.hwnd;
	for (const auto &button : { layout.previous, layout.next, layout.replace, layout.replaceAll }) {
		CHECK(click(button, body) == fixture.search);
	}
	CHECK(click(layout.close, body) == body);		// 閉じれば、本文に戻る
	CHECK(fixture.actions == Actions{ Action::Previous, Action::Next, Action::Replace, Action::ReplaceAll, Action::Close });
	for (const auto &condition : layout.conditions) {
		CHECK(click(condition, body) == fixture.search);
	}
	CHECK(fixture.bar.Checked() == FindBar::Conditions{ true, true, true, true });
	CHECK(fixture.changes == 4);
	CHECK(click(layout.conditions[1], fixture.replacement) == fixture.replacement);		// 帯の中にいれば、そのまま
	CHECK(fixture.bar.Checked() == FindBar::Conditions{ true, false, true, true });

	// ほかの窓を使っている間は、キー入力を奪わない
	const HWND other = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
	SetActiveWindow(other);
	fixture.actions.clear();
	CHECK(click(layout.next, other) == other);
	CHECK(fixture.actions == Actions{ Action::Next });
	DestroyWindow(other);

	// 離れた所で離したら、押したことにしない
	fixture.actions.clear();
	SendMessageW(fixture.bar.Window(), WM_LBUTTONDOWN, MK_LBUTTON, fixture.Middle(layout.next));
	SendMessageW(fixture.bar.Window(), WM_LBUTTONUP, 0, fixture.Middle(layout.previous));
	CHECK(fixture.actions.empty());
}

TEST_CASE("入力欄の枠の中なら、文字の外を押しても、欄に移る") {
	Fixture fixture(720);
	const FindLayout::Area &area = fixture.layout.search;
	fixture.bar.SetSearch("abc");
	fixture.bar.SetCount(L"3/12", false);
	const auto press = [&](float left) {
		fixture.Click({ left, area.top + 1, left + 1, area.top + 2 });
		ReleaseCapture();
	};
	press(area.right - 9);		// 件数の上
	CHECK(GetFocus() == fixture.search);
	Type(L"x");
	CHECK(fixture.bar.Search() == "abcx");
	press(area.left + 2);
	Type(L"y");
	CHECK(fixture.bar.Search() == "yabcx");
	fixture.Click(fixture.layout.replacement);
	ReleaseCapture();
	CHECK(GetFocus() == fixture.replacement);
	CHECK(fixture.bar.Focused());
}

TEST_CASE("検索の欄と、置換の欄のキー") {
	Fixture fixture(720);
	fixture.bar.Focus();
	CHECK(GetFocus() == fixture.search);
	Type(L"会議");
	CHECK(fixture.bar.Search() == "会議");
	CHECK(fixture.changes == 2);
	Key(VK_RETURN);
	Key(VK_RETURN, false, true);
	Key(VK_ESCAPE);
	CHECK(fixture.actions == Actions{ Action::Next, Action::Previous, Action::Close });
	CHECK(GetFocus() == fixture.search);

	SetFocus(fixture.replacement);
	Type(L"打");
	CHECK(fixture.bar.Replacement() == "打");
	CHECK(fixture.replacementChanges == 1);
	CHECK(fixture.changes == 2);
	fixture.actions.clear();
	Key(VK_RETURN);
	Key(VK_ESCAPE);
	CHECK(fixture.actions == Actions{ Action::Replace, Action::Close });

	// もう一度開いても、言葉は残り、すべて選ばれている
	fixture.bar.Close();
	CHECK(GetFocus() == fixture.parent.hwnd);
	fixture.bar.Open(true);
	CHECK(GetFocus() == fixture.parent.hwnd);
	fixture.bar.Focus();
	CHECK(fixture.bar.Search() == "会議");
	CHECK(fixture.bar.Replacement() == "打");
	Type(L"x");
	CHECK(fixture.bar.Search() == "x");
}

TEST_CASE("Tabで、見えている部品を順に回る") {
	Fixture fixture(720);
	fixture.bar.Focus();
	const auto visit = [&](int count, bool back) {
		for (int i = 0; i < count; i++) {
			Key(VK_TAB, false, back);
			CHECK(fixture.bar.Focused());
			if (GetFocus() == fixture.bar.Window()) {
				Key(VK_SPACE);
			}
		}
	};
	// 検索の言葉の次に、置換の文字を打てる。続けて、置換、すべて置換、前へ、次へ、条件4つ、×、検索の欄
	visit(1, false);
	CHECK(GetFocus() == fixture.replacement);
	visit(4, false);
	CHECK(fixture.actions == Actions{ Action::Replace, Action::ReplaceAll, Action::Previous, Action::Next });
	visit(4, false);
	CHECK(fixture.bar.Checked() == FindBar::Conditions{ true, true, true, true });
	visit(2, false);
	CHECK(GetFocus() == fixture.search);
	CHECK(fixture.actions == Actions{ Action::Replace, Action::ReplaceAll, Action::Previous, Action::Next, Action::Close });
	fixture.actions.clear();
	visit(11, true);
	CHECK(GetFocus() == fixture.search);
	CHECK(fixture.actions == Actions{ Action::Close, Action::Next, Action::Previous, Action::ReplaceAll, Action::Replace });
	CHECK(fixture.bar.Checked() == FindBar::Conditions());

	// 1段なら、置換の部品を飛ばす
	fixture.bar.Open(false);
	fixture.bar.Focus();
	Key(VK_TAB, false, true);
	fixture.actions.clear();
	Key(VK_RETURN);
	CHECK(fixture.actions == Actions{ Action::Close });
	Key(VK_TAB);
	CHECK(GetFocus() == fixture.search);

	// 狭くて面が閉じていれば、条件をまとめたボタンだけ。開いていれば、面の中も
	fixture.Resize(400);
	visit(2, false);
	Key(VK_TAB);
	Key(VK_TAB);
	fixture.actions.clear();
	Key(VK_SPACE);
	CHECK(fixture.actions == Actions{ Action::Close });
	Key(VK_TAB, false, true);
	Key(VK_SPACE);
	REQUIRE(fixture.PanelOpen());
	visit(4, false);
	CHECK(fixture.bar.Checked() == FindBar::Conditions{ true, true, true, true });
	fixture.actions.clear();
	visit(1, false);
	CHECK(fixture.actions == Actions{ Action::Close });
}

TEST_CASE("ボタンは、離したときに押したことにする。押し続けても、続きが本文に入らない") {
	Fixture fixture(720, false);
	fixture.bar.Focus();
	Key(VK_TAB);
	const HWND window = GetFocus();
	for (const WPARAM key : { VK_RETURN, VK_SPACE }) {
		fixture.actions.clear();
		SendMessageW(window, WM_KEYDOWN, key, 1);
		SendMessageW(window, WM_KEYDOWN, key, 0x40000001);
		CHECK(fixture.actions.empty());
		SendMessageW(window, WM_KEYUP, key, static_cast<LPARAM>(0xC0000001));
		CHECK(fixture.actions == Actions{ Action::Previous });
	}
	// よそで押したものと、押している間に移ったものでは、押したことにしない
	fixture.actions.clear();
	SendMessageW(window, WM_KEYUP, VK_RETURN, static_cast<LPARAM>(0xC0000001));
	SendMessageW(window, WM_KEYDOWN, VK_SPACE, 1);
	Key(VK_TAB);
	SendMessageW(window, WM_KEYUP, VK_SPACE, static_cast<LPARAM>(0xC0000001));
	CHECK(fixture.actions.empty());
}

TEST_CASE("変換中の文字も、条件の面も、別の窓に出さない") {
	Fixture fixture(300);
	for (const HWND input : { fixture.search, fixture.replacement }) {
		CHECK(SendMessageW(input, SCI_GETIMEINTERACTION, 0, 0) == SC_IME_INLINE);
	}
	fixture.bar.Focus();
	Type(L"会議");
	fixture.Click(fixture.layout.conditions[0]);
	REQUIRE(fixture.PanelOpen());
	std::vector<HWND> windows;
	EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM list) {
		if (IsWindowVisible(window)) {
			reinterpret_cast<std::vector<HWND> *>(list)->push_back(window);
		}
		return TRUE;
	}, reinterpret_cast<LPARAM>(&windows));
	CHECK(windows == std::vector<HWND>{ fixture.parent.hwnd });
}

TEST_CASE("狭ければ、条件を面で選ぶ") {
	Fixture fixture(300);
	const FindLayout::Area menu = fixture.layout.conditions[0];
	REQUIRE(fixture.layout.conditions.size() == 1);
	CHECK_FALSE(fixture.PanelOpen());
	const HWND body = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 100, 100, fixture.parent.hwnd, nullptr, nullptr, nullptr);

	fixture.Click(menu);
	REQUIRE(fixture.PanelOpen());
	CHECK(AreaOf(fixture.panel).top == AreaOf(fixture.bar.Window()).bottom);
	CHECK(AreaOf(fixture.panel).right == fixture.area.right);
	const auto above = [](HWND upper, HWND lower) {
		for (HWND each = upper; each; each = GetWindow(each, GW_HWNDNEXT)) {
			if (each == lower) {
				return true;
			}
		}
		return false;
	};
	CHECK(above(fixture.panel, body));

	// 選んでも閉じない
	for (size_t i = 0; i < 4; i++) {
		fixture.ClickPanel(i);
	}
	CHECK(fixture.bar.Checked() == FindBar::Conditions{ true, true, true, true });
	fixture.ClickPanel(3);
	CHECK(fixture.bar.Checked() == FindBar::Conditions{ true, true, true, false });
	CHECK(fixture.changes == 5);
	CHECK(fixture.PanelOpen());
	CHECK(GetFocus() == fixture.search);

	SUBCASE("もう一度押すと閉じる") {
		CHECK_FALSE(fixture.Translate(fixture.bar.Window(), WM_LBUTTONDOWN, MK_LBUTTON, fixture.Middle(menu)));
		fixture.Click(menu);
		CHECK_FALSE(fixture.PanelOpen());
	}
	SUBCASE("面の中を押しても閉じず、外側を押すと閉じる。押したことは先へ渡す") {
		CHECK_FALSE(fixture.Translate(fixture.panel, WM_LBUTTONDOWN));
		CHECK(fixture.PanelOpen());
		for (const UINT message : { WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_NCLBUTTONDOWN }) {
			CHECK_FALSE(fixture.Translate(body, message));
			CHECK_FALSE(fixture.PanelOpen());
			fixture.Click(menu);
			CHECK(fixture.PanelOpen());
		}
		CHECK_FALSE(fixture.Translate(fixture.bar.Window(), WM_LBUTTONDOWN, MK_LBUTTON, fixture.Middle(fixture.layout.next)));
		CHECK_FALSE(fixture.PanelOpen());
	}
	SUBCASE("Escは、面だけを閉じる") {
		CHECK(fixture.Translate(body, WM_KEYDOWN, VK_ESCAPE));
		CHECK_FALSE(fixture.PanelOpen());
		CHECK_FALSE(fixture.Translate(body, WM_KEYDOWN, VK_ESCAPE));
		fixture.Click(menu);
		fixture.bar.Focus();
		Key(VK_ESCAPE);
		CHECK_FALSE(fixture.PanelOpen());
		CHECK(fixture.actions.empty());
		Key(VK_ESCAPE);
		CHECK(fixture.actions == Actions{ Action::Close });
	}
	SUBCASE("窓の大きさを変えると閉じる。同じ大きさなら閉じない") {
		fixture.bar.SetArea(fixture.area);
		CHECK(fixture.PanelOpen());
		fixture.Resize(320);
		CHECK_FALSE(fixture.PanelOpen());
	}
	SUBCASE("帯を閉じると、一緒に閉じる") {
		fixture.bar.Close();
		CHECK_FALSE(fixture.PanelOpen());
	}
}

TEST_CASE("いた部品がなくなったら、代わりのものへ移る") {
	Fixture fixture(720);
	fixture.bar.Focus();
	for (int i = 0; i < 7; i++) {
		Key(VK_TAB);
	}
	Key(VK_SPACE);
	CHECK(fixture.bar.Checked().word);
	fixture.Resize(300);
	CHECK(fixture.bar.Focused());
	Key(VK_SPACE);
	CHECK(fixture.PanelOpen());
	fixture.Resize(720);
	CHECK(fixture.bar.Focused());
	Key(VK_SPACE);
	CHECK(fixture.bar.Checked().matchCase);

	SetFocus(fixture.replacement);
	fixture.bar.Open(false);
	CHECK(GetFocus() == fixture.search);
}

TEST_CASE("矢印で、検索した言葉をたどる。いちばん下は打ちかけの言葉") {
	Fixture fixture(720);
	fixture.bar.Focus();
	const auto type = [&](const wchar_t *text) {
		Key('A', true);
		Type(text);
	};
	Key(VK_UP);
	CHECK(fixture.changes == 0);
	for (const wchar_t *const text : { L"会議", L"資料", L"会議", L"議事録" }) {
		type(text);
		Key(VK_RETURN);
	}
	type(L"打ちかけ");
	fixture.changes = 0;
	const auto press = [&](int key) {
		Key(key);
		return fixture.bar.Search();
	};
	CHECK(press(VK_UP) == "議事録");
	CHECK(press(VK_UP) == "会議");
	CHECK(press(VK_UP) == "資料");
	CHECK(press(VK_UP) == "資料");
	CHECK(fixture.changes == 3);
	CHECK(press(VK_DOWN) == "会議");
	CHECK(press(VK_DOWN) == "議事録");
	CHECK(press(VK_DOWN) == "打ちかけ");
	CHECK(press(VK_DOWN) == "打ちかけ");
	CHECK(fixture.changes == 6);

	// 検索した直後は、1つ前から始まる
	Key(VK_RETURN);
	CHECK(press(VK_UP) == "議事録");
	// たどった言葉を直したら、それが打ちかけの言葉になる
	Type(L"2");
	CHECK(fixture.bar.Search() == "議事録2");
	CHECK(press(VK_UP) == "打ちかけ");
	CHECK(press(VK_DOWN) == "議事録2");

	// 閉じるときも残る。空は残さない
	fixture.bar.Close();
	fixture.bar.Open(true);
	fixture.bar.SetSearch("");
	fixture.bar.Remember();
	fixture.bar.Focus();
	CHECK(press(VK_UP) == "議事録2");
}

TEST_CASE("ボタンに乗せると、説明を出す") {
	Fixture fixture(720);
	const HWND bar = fixture.bar.Window();
	const auto hover = [&](const FindLayout::Area &area) {
		SendMessageW(bar, WM_MOUSEMOVE, 0, fixture.Middle(area));
		SendMessageW(bar, WM_MOUSEHOVER, 0, fixture.Middle(area));
	};
	SendMessageW(bar, WM_MOUSEMOVE, 0, fixture.Middle(fixture.layout.previous));
	CHECK(fixture.tips.empty());
	hover(fixture.layout.previous);
	hover(fixture.layout.next);
	hover(fixture.layout.conditions[0]);
	hover(fixture.layout.search);
	hover(fixture.layout.close);
	SendMessageW(bar, WM_MOUSELEAVE, 0, 0);
	SendMessageW(bar, WM_MOUSELEAVE, 0, 0);
	CHECK(fixture.tips == std::vector<std::wstring>{ L"前を検索　Shift+F3", L"", L"次を検索　F3", L"", L"大小区別", L"", L"閉じる　Esc", L"" });
	std::vector<FindLayout::Area> buttons = fixture.layout.conditions;
	buttons.insert(buttons.end(), { fixture.layout.replace, fixture.layout.replaceAll });
	fixture.Resize(300);
	buttons.push_back(fixture.layout.conditions[0]);
	for (size_t i = 0; i < buttons.size(); i++) {
		fixture.Resize(i + 1 < buttons.size() ? 720 : 300);
		fixture.tips.clear();
		hover(buttons[i]);
		CHECK(fixture.tips.size() == 1);
		SendMessageW(bar, WM_MOUSELEAVE, 0, 0);
	}
	fixture.Resize(720);

	// 押したら消し、そのまま動かしても出さない。閉じても残さない
	fixture.tips.clear();
	hover(fixture.layout.next);
	fixture.Click(fixture.layout.next);
	SendMessageW(bar, WM_MOUSEMOVE, 0, fixture.Middle(fixture.layout.next) + 1);
	CHECK(fixture.tips == std::vector<std::wstring>{ L"次を検索　F3", L"" });
	hover(fixture.layout.close);
	fixture.bar.Close();
	CHECK(fixture.tips == std::vector<std::wstring>{ L"次を検索　F3", L"", L"閉じる　Esc", L"" });
}

TEST_CASE("今いる欄と、オンの条件を、色で見分けられる") {
	Fixture fixture(720);
	const HWND bar = fixture.bar.Window();
	const FindLayout &layout = fixture.layout;
	const auto frame = [&](const FindLayout::Area &area) { return Pixel(bar, area.left + 20, area.top + 0.5f); };
	CHECK(frame(layout.search) == Bgr(colors.track));
	fixture.bar.Focus();
	CHECK(frame(layout.search) == Bgr(colors.text));
	CHECK(frame(layout.replacement) == Bgr(colors.track));
	SetFocus(fixture.replacement);
	CHECK(frame(layout.search) == Bgr(colors.track));
	CHECK(frame(layout.replacement) == Bgr(colors.text));

	const auto inside = [&](const FindLayout::Area &area) { return Pixel(bar, area.left + 4, area.top + 6); };
	CHECK(inside(layout.conditions[2]) == Bgr(colors.button));
	fixture.bar.Check({ .regex = true });
	CHECK(fixture.changes == 0);
	CHECK(inside(layout.conditions[2]) == Bgr(colors.on));
	CHECK(inside(layout.conditions[1]) == Bgr(colors.button));
	fixture.Resize(300);
	CHECK(inside(layout.conditions[0]) == Bgr(colors.on));
	fixture.bar.Check({});
	CHECK(inside(layout.conditions[0]) == Bgr(colors.button));
	CHECK(Pixel(bar, 2, 67.5f) == Bgr(colors.line));
}

TEST_CASE("本文にいる間は、時計を動かさない") {
	Fixture fixture(720);
	fixture.bar.Focus();
	Type(L"会議");
	fixture.bar.SetCount(L"3/12", false);
	SetFocus(fixture.parent.hwnd);
	Pump(fixture.parent.hwnd, 200);
	CHECK(Pump(fixture.parent.hwnd, 1500) == 0);
}

TEST_CASE("本体が先に消えても、帯を片付けられる") {
	const Painter painter;
	Parent parent;
	FindBar bar(parent.hwnd, painter);
	bar.Open(true);
	bar.SetArea(parent.Resize(300));
	bar.Focus();
	DestroyWindow(parent.hwnd);
	CHECK(bar.Window() == nullptr);
	CHECK_FALSE(bar.Focused());
	bar.SetSearch("会議");
	CHECK(bar.Search().empty());
	bar.SetCount(L"1/1", false);
	bar.Focus();
	bar.Close();
	bar.Open(false);
	bar.SetArea({ 0, 0, 10, 10 });
}

TEST_CASE("注意は、空を渡すまで残る。後から出したお知らせが消えれば、また出る") {
	Parent parent;
	const Painter painter;
	Notice notice(parent.hwnd, painter);
	const std::wstring warning = L"( が閉じられていません";
	const auto visible = [&] { return IsWindowVisible(notice.Window()) != FALSE; };
	notice.SetArea(parent.Resize(300));
	notice.Show(L"見つかりません");		// 4秒の時計を残さない
	notice.Warn(warning);
	CHECK(notice.Shown() == warning);
	CHECK(Pump(parent.hwnd, 4500) == 0);
	CHECK(visible());
	RECT client = {};
	GetClientRect(notice.Window(), &client);
	CHECK(client.bottom == Scale(notice.Window(), Notice::height));
	notice.Tip(L"次を検索　F3");
	CHECK(notice.Shown() == warning);
	notice.Tip({});
	notice.Hide();
	CHECK(visible());

	notice.Show(L"見つかりません");
	CHECK(notice.Shown() == L"見つかりません");
	CHECK(notice.Warning() == warning);
	Pump(parent.hwnd, 4500);
	CHECK(notice.Shown() == warning);
	notice.Show(L"保存できませんでした", { L"名前を付けて保存" });
	notice.Dismiss();
	CHECK(notice.Shown() == L"保存できませんでした");
	notice.Warn({});
	CHECK(notice.Shown() == L"保存できませんでした");
	notice.Hide();
	CHECK_FALSE(visible());
	notice.Show(L"見つかりません");
	notice.Dismiss();
	CHECK_FALSE(visible());
}

int main(int count, char **arguments) {
	SetConsoleOutputCP(CP_UTF8);
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	doctest::Context context(count, arguments);
	const int result = context.run();
	Scintilla_ReleaseResources();
	OleUninitialize();
	return result;
}
