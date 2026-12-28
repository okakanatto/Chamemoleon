// 画面の部品を本物の窓で動かし、押したときとキーの動きを確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "app/Candidates.hpp"
#include "app/Notice.hpp"
#include "app/Panel.hpp"
#include "app/Sheet.hpp"
#include "app/StatusBar.hpp"
#include "app/TabBar.hpp"

#include <Scintilla.h>
#include <dimm.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

// 日本語入力を作る側のもの。imm.h には書かれていない
extern "C" {
__declspec(dllimport) INPUTCONTEXT *WINAPI ImmLockIMC(HIMC);
__declspec(dllimport) BOOL WINAPI ImmUnlockIMC(HIMC);
__declspec(dllimport) HIMCC WINAPI ImmReSizeIMCC(HIMCC, DWORD);
__declspec(dllimport) void *WINAPI ImmLockIMCC(HIMCC);
__declspec(dllimport) BOOL WINAPI ImmUnlockIMCC(HIMCC);
}

namespace {

struct Parent {
	Parent() {
		WNDCLASSW windowClass = {};
		windowClass.lpfnWndProc = DefWindowProcW;
		windowClass.hInstance = GetModuleHandleW(nullptr);
		windowClass.lpszClassName = L"PartsTest";
		RegisterClassW(&windowClass);
		hwnd = CreateWindowExW(0, L"PartsTest", L"", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 10, 10,
			nullptr, nullptr, windowClass.hInstance, nullptr);
		Resize(960);
	}
	~Parent() {
		DestroyWindow(hwnd);
	}
	RECT Resize(int width) {
		area = { 0, 0, Scale(hwnd, width), Scale(hwnd, 300) };
		SetWindowPos(hwnd, nullptr, 0, 0, area.right, area.bottom, SWP_NOZORDER | SWP_NOMOVE);
		return area;
	}

	HWND hwnd = nullptr;
	RECT area = {};
};

void Pump(DWORD milliseconds) {
	const ULONGLONG end = GetTickCount64() + milliseconds;
	do {
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
		Sleep(5);
	} while (GetTickCount64() < end);
}

LPARAM At(const Part &part, float x, float y) {
	return MAKELPARAM(Scale(part.Window(), static_cast<int>(x)), Scale(part.Window(), static_cast<int>(y)));
}

void Press(const Part &part, float x, float y) {
	SendMessageW(part.Window(), WM_LBUTTONDOWN, MK_LBUTTON, At(part, x, y));
}

void Release(const Part &part, float x, float y) {
	SendMessageW(part.Window(), WM_LBUTTONUP, 0, At(part, x, y));
}

void Key(WPARAM key) {
	SendMessageW(GetFocus(), WM_KEYDOWN, key, 1);
	SendMessageW(GetFocus(), WM_KEYUP, key, static_cast<LPARAM>(0xC0000001));
}

void ShiftTab() {
	BYTE state[256] = {};
	state[VK_SHIFT] = 0x80;
	SetKeyboardState(state);
	Key(VK_TAB);
	state[VK_SHIFT] = 0;
	SetKeyboardState(state);
}

void Type(const wchar_t *text) {
	for (; *text; text++) {
		SendMessageW(GetFocus(), WM_CHAR, *text, 1);
	}
}

// 高さ。96dpiでの値
float HeightOf(const Part &part) {
	RECT client = {};
	GetClientRect(part.Window(), &client);
	return Unscale(part.Window(), client.bottom);
}

// 日本語入力に代わって、その欄の候補を入れ替える。知らせは送らない
void Offer(HWND field, const std::vector<std::wstring> &items, DWORD selected = 0) {
	constexpr size_t head = 36;		// CANDIDATEINFO の長さ。長さは、どれもDWORDで数える
	std::vector<DWORD> list(6 + items.size());
	list[2] = static_cast<DWORD>(items.size());
	list[3] = selected;
	list[4] = selected / 9 * 9;
	list[5] = 9;
	for (size_t i = 0; i < items.size(); i++) {
		const size_t start = list.size();
		list[6 + i] = static_cast<DWORD>(start * sizeof(DWORD));
		list.resize(start + items[i].size() / 2 + 1);
		std::memcpy(&list[start], items[i].data(), items[i].size() * sizeof(wchar_t));
	}
	list[0] = static_cast<DWORD>(list.size() * sizeof(DWORD));
	std::vector<DWORD> info(head);
	info[0] = static_cast<DWORD>((head + list.size()) * sizeof(DWORD));
	info[1] = items.empty() ? 0 : 1;
	info[2] = head * sizeof(DWORD);
	info.insert(info.end(), list.begin(), list.end());
	const HIMC context = ImmGetContext(field);
	INPUTCONTEXT *const input = ImmLockIMC(context);
	REQUIRE(input);
	input->hCandInfo = ImmReSizeIMCC(input->hCandInfo, info[0]);
	std::memcpy(ImmLockIMCC(input->hCandInfo), info.data(), info[0]);
	ImmUnlockIMCC(input->hCandInfo);
	ImmUnlockIMC(context);
	ImmReleaseContext(field, context);
}

COLORREF Pixel(const Part &part, int x, int y) {
	UpdateWindow(part.Window());
	const HDC dc = GetDC(part.Window());
	const COLORREF color = GetPixel(dc, x, y);
	ReleaseDC(part.Window(), dc);
	return color;
}

}

TEST_CASE("名前の真ん中を省き、末尾と拡張子を残す") {
	const Painter painter;
	REQUIRE(painter.Ready());
	const std::wstring name = L"2026-12-25_定例会議の進め方と想定問答_最終版.txt";
	const float full = painter.Width(name);
	CHECK(painter.Shorten(name, full) == name);
	for (float width = 60; width < full; width += 7) {
		const std::wstring shown = painter.Shorten(name, width);
		INFO(width);
		CHECK(painter.Width(shown) <= width);
		CHECK(shown.find(L'…') != shown.npos);
		CHECK(shown.substr(shown.size() - 4) == L".txt");
	}
	CHECK(painter.Shorten(name, full - 1).size() >= name.size() - 2);
	CHECK(painter.Shorten(L"", 10) == L"");
}

TEST_CASE("2つで1文字のものを、途中で切らない") {
	const Painter painter;
	const std::wstring name = L"𠮷𠮷𠮷𠮷𠮷𠮷𠮷𠮷𠮷𠮷.txt";
	for (float width = 30; width < painter.Width(name); width += 3) {
		const std::wstring shown = painter.Shorten(name, width);
		const size_t cut = shown.find(L'…');
		INFO(width);
		REQUIRE(cut != shown.npos);
		CHECK(cut % 2 == 0);
		CHECK((shown.size() - 4 - cut - 1) % 2 == 0);
	}
}

TEST_CASE("長い文は折り返す") {
	const Painter painter;
	const float line = painter.Height(L"あ", 200);
	CHECK(painter.Height(L"保存していない変更があります", 60) > line * 2);
	if (!GetProcAddress(GetModuleHandleW(L"ntdll"), "wine_get_version")) {	// Wineは、切れ目のない所で折り返さない
		CHECK(painter.Height(L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 100) > line * 2);
	}
}

TEST_CASE("部品を、決めた色で描く") {
	Parent parent;
	const Painter painter;
	StatusBar status(parent.hwnd, painter);
	CHECK_FALSE(IsWindowVisible(status.Window()));
	status.Place({ 0, 0, parent.area.right, Scale(parent.hwnd, StatusBar::height) });
	status.Set(L"議題.txt", { L"3:8" });
	CHECK(Pixel(status, 0, 0) == Bgr(colors.line));
	CHECK(Pixel(status, 1, Scale(parent.hwnd, 12)) == Bgr(colors.bar));
	status.Place({});
	CHECK_FALSE(IsWindowVisible(status.Window()));
}

TEST_CASE("今の状態の目を塗る。相手から見えるときは、パネルごと色を変える") {
	Parent parent;
	const Painter painter;
	Panel panel(parent.hwnd, painter);
	panel.SetArea(parent.Resize(420));
	const auto check = [&](uint32_t hiddenEye, uint32_t visibleEye, uint32_t ground) {
		const auto color = [&](int x) { return Pixel(panel, Scale(parent.hwnd, x), Scale(parent.hwnd, 12)); };
		CHECK(color(48) == Bgr(hiddenEye));
		CHECK(color(76) == Bgr(visibleEye));
		CHECK(color(104) == Bgr(ground));
	};
	check(colors.hidden, colors.button, colors.panel);
	CHECK(panel.Set({ .hidden = false }));
	check(colors.visible, colors.shareIcon, colors.visible);
	CHECK_FALSE(panel.Set({ .hidden = false, .pinned = true }));
	CHECK(panel.Set({}));
	check(colors.hidden, colors.button, colors.panel);
}

TEST_CASE("パネルのボタンは、どの幅でも押せて、乗せると説明が出る") {
	Parent parent;
	const Painter painter;
	Panel panel(parent.hwnd, painter);
	std::vector<Panel::Button> pressed;
	std::wstring tip;
	panel.onPress = [&](Panel::Button button) { pressed.push_back(button); };
	panel.onTip = [&](const std::wstring &text) { tip = text; };
	PanelLayout::Widths widths = { { painter.Width(L"速さ"), painter.Width(L"文字"), painter.Width(L"透明度") }, { painter.Width(L"800字/分"), painter.Width(L"400%"), painter.Width(L"80%") } };
	for (const int width : { 240, 420, 720, 960 }) {
		panel.SetArea(parent.Resize(width));
		PanelLayout layout;
		layout.Arrange(widths, static_cast<float>(width));
		pressed.clear();
		for (const PanelLayout::Item item : { PanelLayout::Menu, PanelLayout::Pin, PanelLayout::Play, PanelLayout::Top }) {
			const float x = layout.items[item].right - 5;
			tip.clear();
			SendMessageW(panel.Window(), WM_MOUSEMOVE, 0, At(panel, x, 20));
			SendMessageW(panel.Window(), WM_MOUSEHOVER, 0, At(panel, x, 20));
			CHECK_FALSE(tip.empty());
			Press(panel, x, 20);
			Release(panel, x, 20);
		}
		CHECK(pressed == std::vector{ Panel::MenuButton, Panel::PinButton, Panel::PlayButton, Panel::TopButton });
	}
	// 目は、今の状態でないほうだけ
	const auto eyes = [&] {
		pressed.clear();
		for (const float x : { 58.f, 86.f }) {
			Press(panel, x, 20);
			Release(panel, x, 20);
		}
		return pressed;
	};
	CHECK(eyes() == std::vector{ Panel::ShowEye });
	panel.Set({ .hidden = false });
	CHECK(eyes() == std::vector{ Panel::HideEye });
}

TEST_CASE("パネルのスライダーを、つまむ、押す、ホイールで動かす") {
	Parent parent;
	const Painter painter;
	Panel panel(parent.hwnd, painter);
	Panel::State state;
	int turned = 0;
	panel.onTurn = [&](Panel::Dial dial, int value) {
		turned++;
		state.values[dial] = value;
		panel.Set(state);
	};
	panel.SetArea(parent.Resize(240));
	RECT client = {};
	const auto tall = [&] {
		GetClientRect(panel.Window(), &client);
		return client.bottom > Scale(parent.hwnd, Panel::height);
	};
	const auto adjust = [&] {
		Press(panel, 220, 20);
		Release(panel, 220, 20);
	};
	CHECK_FALSE(tall());
	adjust();
	REQUIRE(tall());

	// 「調整」の面の3段。溝は、名前と値の間の全部
	const auto row = [](int dial) { return 40.f + 8 + 28 * static_cast<float>(dial) + 14; };
	const auto drag = [&](float from, float to, int dial) {
		Press(panel, from, row(dial));
		SendMessageW(panel.Window(), WM_MOUSEMOVE, MK_LBUTTON, At(panel, to, 500));		// 縦にずれても、つまんだまま
		Release(panel, to, 500);
	};
	drag(100, 239, 0);
	CHECK(state.values[0] == 800);
	drag(120, 1, 0);
	CHECK(state.values[0] == 100);
	Press(panel, 110, row(1));
	CHECK(state.values[1] > 100);		// 溝を押したら、そこへ動く
	Release(panel, 110, row(1));
	turned = 0;
	Press(panel, 111, row(1));			// つまみの上なら、押しただけでは動かない
	Release(panel, 111, row(1));
	CHECK(turned == 0);
	drag(100, 239, 2);
	CHECK(state.values[2] == 80);
	SendMessageW(panel.Window(), WM_MOUSEMOVE, 0, At(panel, 60, row(2)));		// 離した後は、動かない
	CHECK(state.values[2] == 80);

	POINT at = { Scale(parent.hwnd, 100), Scale(parent.hwnd, static_cast<int>(row(1))) };
	ClientToScreen(panel.Window(), &at);
	const auto roll = [&](int delta) { SendMessageW(panel.Window(), WM_MOUSEWHEEL, static_cast<WPARAM>(delta) << 16, MAKELPARAM(at.x, at.y)); };
	const int before = state.values[1];
	roll(WHEEL_DELTA);
	CHECK(state.values[1] == before + 10);
	roll(-WHEEL_DELTA / 2);
	CHECK(state.values[1] == before + 10);
	roll(-WHEEL_DELTA / 2);
	CHECK(state.values[1] == before);

	// 閉じ方：もう一度押す、Esc、外側を押す、幅が変わる
	adjust();
	CHECK_FALSE(tall());
	const auto closes = [&](HWND window, UINT message, WPARAM key, float x, float y) {
		adjust();
		REQUIRE(tall());
		MSG sent = {};
		sent.hwnd = window;
		sent.message = message;
		sent.wParam = key;
		sent.lParam = At(panel, x, y);
		const bool eaten = panel.Translate(sent);
		CHECK_FALSE(tall());
		return eaten;
	};
	CHECK(closes(parent.hwnd, WM_KEYDOWN, VK_ESCAPE, 0, 0));
	CHECK_FALSE(closes(parent.hwnd, WM_LBUTTONDOWN, 0, 100, 200));
	CHECK_FALSE(closes(panel.Window(), WM_LBUTTONDOWN, 0, 20, 20));
	adjust();
	MSG inside = {};
	inside.hwnd = panel.Window();
	inside.message = WM_LBUTTONDOWN;
	inside.lParam = At(panel, 100, row(1));
	CHECK_FALSE(panel.Translate(inside));
	CHECK(tall());
	panel.SetArea(parent.Resize(250));
	CHECK_FALSE(tall());
}

TEST_CASE("本体が先に消えても、部品を片付けられる") {
	const Painter painter;
	Parent parent;
	Sheet sheet(parent.hwnd, painter);
	Notice notice(parent.hwnd, painter);
	sheet.SetArea(parent.area);
	sheet.Open({ .text = L"行番号", .number = true, .buttons = { L"移動", L"やめる" } }, {});
	DestroyWindow(parent.hwnd);
	CHECK(sheet.Window() == nullptr);
	CHECK(notice.Window() == nullptr);
	sheet.Cancel();
	notice.Show(L"見つかりません");
	notice.Hide();
}

TEST_CASE("タブを押す") {
	Parent parent;
	const Painter painter;
	TabBar tabs(parent.hwnd, painter);
	std::vector<size_t> selected;
	std::vector<size_t> closed;
	std::vector<std::wstring> tips;
	tabs.onSelect = [&](size_t index) { selected.push_back(index); };
	tabs.onClose = [&](size_t index) { closed.push_back(index); };
	tabs.onTip = [&](const std::wstring &text) { tips.push_back(text); };
	tabs.Place({ 0, 0, parent.area.right, Scale(parent.hwnd, TabBar::height) });
	tabs.Set({ { L"a", L"C:\\a" }, { L"b", L"C:\\b" }, { L"c", L"C:\\c", true } }, 0);

	// 短い名前なので、幅はどれも80
	Press(tabs, 40, 10);
	CHECK(selected.empty());
	Press(tabs, 100, 10);
	Press(tabs, 180, 10);
	Press(tabs, 500, 10);
	CHECK(selected == std::vector<size_t>{ 1, 2 });

	const auto middle = [&](UINT message, float x) { SendMessageW(tabs.Window(), message, 0, At(tabs, x, 10)); };
	middle(WM_MBUTTONDOWN, 40);
	middle(WM_MBUTTONUP, 40);
	middle(WM_MBUTTONDOWN, 100);
	middle(WM_MBUTTONUP, 180);
	CHECK(closed == std::vector<size_t>{ 0 });

	SendMessageW(tabs.Window(), WM_MOUSEMOVE, 0, At(tabs, 100, 10));
	CHECK(tips.empty());
	SendMessageW(tabs.Window(), WM_MOUSEHOVER, 0, At(tabs, 100, 10));
	SendMessageW(tabs.Window(), WM_MOUSEMOVE, 0, At(tabs, 180, 10));
	SendMessageW(tabs.Window(), WM_MOUSEHOVER, 0, At(tabs, 180, 10));
	SendMessageW(tabs.Window(), WM_MOUSELEAVE, 0, 0);
	SendMessageW(tabs.Window(), WM_MOUSELEAVE, 0, 0);
	CHECK(tips == std::vector<std::wstring>{ L"C:\\b", L"", L"C:\\c", L"" });
}

TEST_CASE("確認の面を、キーだけで操作する") {
	Parent parent;
	const Painter painter;
	Sheet sheet(parent.hwnd, painter);
	sheet.SetArea(parent.area);
	std::vector<int> results;
	const Sheet::Done done = [&](int button, const std::wstring &) {
		CHECK_FALSE(sheet.IsOpen());
		CHECK_FALSE(IsWindowVisible(sheet.Window()));
		results.push_back(button);
	};
	const auto ask = [&](std::optional<size_t> enter) {
		SetFocus(parent.hwnd);
		sheet.Open({ .text = L"保存していない変更があります", .names = { L"a.txt" },
			.buttons = { L"保存して閉じる", L"保存せずに閉じる", L"やめる" }, .enter = enter }, done);
		REQUIRE(sheet.IsOpen());
		REQUIRE(GetFocus() == sheet.Window());
		results.clear();
	};

	SUBCASE("Enterは、決まったボタンにいるときだけ") {
		ask(0);
		for (int i = 0; i < 2; i++) {
			Key(VK_TAB);
			Key(VK_RETURN);
			CHECK(sheet.IsOpen());
		}
		Key(VK_TAB);
		Key(VK_RETURN);
		CHECK(results == std::vector<int>{ 0 });
		CHECK(GetFocus() == parent.hwnd);
	}
	SUBCASE("Enterもスペースも、離したときに決める。押し続けても、続きが本文に入らない") {
		for (const WPARAM key : { VK_RETURN, VK_SPACE }) {
			ask(0);
			SendMessageW(GetFocus(), WM_KEYDOWN, key, 1);
			SendMessageW(GetFocus(), WM_KEYDOWN, key, 0x40000001);
			CHECK(sheet.IsOpen());
			SendMessageW(GetFocus(), WM_KEYUP, key, static_cast<LPARAM>(0xC0000001));
			CHECK(results == std::vector<int>{ 0 });
		}
		// 押している間に移ったら、決めない
		ask(0);
		SendMessageW(GetFocus(), WM_KEYDOWN, VK_RETURN, 1);
		Key(VK_TAB);
		SendMessageW(GetFocus(), WM_KEYUP, VK_RETURN, static_cast<LPARAM>(0xC0000001));
		CHECK(sheet.IsOpen());
		sheet.Cancel();
	}
	SUBCASE("決まったものがなければ、Enterでは閉じない。スペースは「やめる」から") {
		ask(std::nullopt);
		Key(VK_RETURN);
		CHECK(sheet.IsOpen());
		Key(VK_SPACE);
		CHECK(results == std::vector<int>{ 2 });
	}
	SUBCASE("よそで押したEnterとスペースでは決めない") {
		ask(0);
		SendMessageW(GetFocus(), WM_KEYDOWN, VK_RETURN, 0x40000001);
		SendMessageW(GetFocus(), WM_KEYUP, VK_RETURN, static_cast<LPARAM>(0xC0000001));
		SendMessageW(GetFocus(), WM_KEYUP, VK_SPACE, static_cast<LPARAM>(0xC0000001));
		CHECK(sheet.IsOpen());
		sheet.Cancel();
	}
	SUBCASE("TabとShift+Tabで一回りする") {
		for (int tabs = 0; tabs < 5; tabs++) {
			ask(0);
			for (int i = 0; i < tabs; i++) {
				Key(VK_TAB);
			}
			Key(VK_SPACE);
			CHECK(results == std::vector<int>{ tabs % 3 });
		}
		ask(0);
		ShiftTab();
		Key(VK_SPACE);
		CHECK(results == std::vector<int>{ 2 });
	}
	SUBCASE("Escでやめる") {
		ask(0);
		Key(VK_ESCAPE);
		CHECK(results == std::vector<int>{ Sheet::cancelled });
		sheet.Cancel();
		CHECK(results.size() == 1);
	}
	SUBCASE("開いたまま次を開くと、前のものは取りやめになる") {
		ask(0);
		sheet.Open({ .text = L"次", .buttons = { L"やめる" } }, done);
		CHECK(results == std::vector<int>{ Sheet::cancelled });
		CHECK(sheet.IsOpen());
		sheet.Cancel();
	}
	SUBCASE("閉じた知らせの中で、次を開ける") {
		sheet.Open({ .text = L"前", .buttons = { L"はい" }, .enter = 0 }, [&](int, const std::wstring &) { ask(0); });
		Key(VK_RETURN);
		CHECK(sheet.IsOpen());
		Key(VK_RETURN);
		CHECK(results == std::vector<int>{ 0 });
	}
}

TEST_CASE("行番号を入れる") {
	Parent parent;
	const Painter painter;
	Sheet sheet(parent.hwnd, painter);
	sheet.SetArea(parent.area);
	int result = 99;
	std::wstring number;
	const auto ask = [&] {
		sheet.Open({ .text = L"行番号", .number = true, .buttons = { L"移動", L"やめる" }, .enter = 0 },
			[&](int button, const std::wstring &text) { result = button; number = text; });
	};
	ask();
	CHECK(GetParent(GetFocus()) == sheet.Window());
	Type(L"1a２\t2-3");
	Key(VK_RETURN);
	CHECK(result == 0);
	CHECK(number == L"123");

	// 入力欄、移動、やめる、の順に回る。「やめる」にいるEnterでは移動しない
	ask();
	Type(L"5");
	Key(VK_TAB);
	CHECK(GetFocus() == sheet.Window());
	Key(VK_TAB);
	Key(VK_RETURN);
	CHECK(sheet.IsOpen());
	Key(VK_TAB);
	CHECK(GetParent(GetFocus()) == sheet.Window());
	ShiftTab();
	Key(VK_SPACE);
	CHECK(result == 1);
	CHECK(number == L"5");

	ask();
	Type(L"1234567890123");
	Key(VK_ESCAPE);
	CHECK(result == Sheet::cancelled);
	CHECK(number == L"123456789");
	ask();
	Key(VK_RETURN);
	CHECK(number.empty());

	// よそで押したままのEnterでは決めない。数字でないものは、貼り付けても入らない
	ask();
	SendMessageW(GetFocus(), WM_KEYDOWN, VK_RETURN, 0x40000001);
	SendMessageW(GetFocus(), WM_KEYUP, VK_RETURN, static_cast<LPARAM>(0xC0000001));
	CHECK(sheet.IsOpen());
	SendMessageW(GetFocus(), SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>("12a3"));
	SendMessageW(GetFocus(), SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>("4567890123"));
	Key(VK_RETURN);
	CHECK(number == L"124567890");
}

TEST_CASE("確認の面を、マウスで操作する") {
	Parent parent;
	const Painter painter;
	Sheet sheet(parent.hwnd, painter);
	int result = 99;
	for (const int width : { 240, 420, 960 }) {
		INFO(width);
		sheet.SetArea(parent.Resize(width));
		sheet.Open({ .text = L"保存していない変更があります", .names = { L"a.txt", L"b.txt" },
			.buttons = { L"保存して閉じる", L"保存せずに閉じる", L"やめる" }, .enter = 0 },
			[&](int button, const std::wstring &) { result = button; });
		const float bottom = HeightOf(sheet) - 1 - 8 - 14;		// いちばん下の段の、ボタンの中央
		Press(sheet, 20, bottom);
		Release(sheet, 20, 20);
		CHECK(sheet.IsOpen());
		Press(sheet, 20, bottom);
		Release(sheet, 20, bottom);
		CHECK(result == (width == 240 ? 2 : 0));		// 狭いと、最後のボタンだけが次の段に来る
	}
}

TEST_CASE("高さが足りなければ、ファイル名を下から省く") {
	Parent parent;
	const Painter painter;
	Sheet sheet(parent.hwnd, painter);
	const auto height = [&](int names, int room) {
		sheet.SetArea({ 0, 0, parent.area.right, Scale(parent.hwnd, room) });
		sheet.Open({ .text = L"保存していない変更があります", .names = std::vector<std::wstring>(static_cast<size_t>(names), L"a.txt"), .buttons = { L"やめる" } }, {});
		return HeightOf(sheet);
	};
	const float none = height(0, 300);
	const float one = height(1, 300);
	CHECK(one > none);
	CHECK(height(5, static_cast<int>(one)) == one);
	CHECK(height(5, static_cast<int>(one) - 1) == none);
	CHECK(height(5, 50) == 50);
}

TEST_CASE("お知らせ") {
	Parent parent;
	const Painter painter;
	Notice notice(parent.hwnd, painter);
	Notice timed(parent.hwnd, painter);
	const auto visible = [](const Notice &each) { return IsWindowVisible(each.Window()) != FALSE; };
	int pressed = -1;
	const auto show = [&] {
		notice.Show(L"ほかのソフトで変更されました", { L"読み直す", L"このまま" }, [&](size_t button) {
			CHECK_FALSE(visible(notice));
			pressed = static_cast<int>(button);
		});
	};
	notice.SetArea(parent.area);
	timed.SetArea(parent.area);
	CHECK_FALSE(visible(notice));

	SUBCASE("ボタンがなければ4秒で消え、あれば残る") {
		show();
		timed.Show(L"見つかりません");
		CHECK(HeightOf(timed) == Notice::height);
		Pump(3000);
		CHECK(visible(timed));
		Pump(1500);
		CHECK_FALSE(visible(timed));
		CHECK(visible(notice));
	}
	SUBCASE("ボタンは、消してから知らせる。× は消すだけ") {
		show();
		const float first = 12 + painter.Width(L"ほかのソフトで変更されました") + 6 + 10;
		Press(notice, first, 14);
		Release(notice, first, 14);
		CHECK(pressed == 0);
		CHECK_FALSE(visible(notice));

		pressed = -1;
		show();
		Press(notice, 960 - 17, 14);
		Release(notice, 960 - 17, 14);
		CHECK(pressed == -1);
		CHECK_FALSE(visible(notice));
	}
	SUBCASE("お知らせが出ている間は、説明を出さない") {
		notice.Tip(L"C:\\a.txt");
		CHECK(visible(notice));
		notice.Tip({});
		CHECK_FALSE(visible(notice));
		show();
		notice.Tip(L"C:\\a.txt");
		notice.Tip({});
		CHECK(visible(notice));
		notice.Hide();
		CHECK_FALSE(visible(notice));
	}
	SUBCASE("狭ければ、折り返して高くする") {
		notice.SetArea(parent.Resize(240));
		show();
		CHECK(HeightOf(notice) > Notice::height);
		notice.SetArea(parent.Resize(960));
		CHECK(HeightOf(notice) == Notice::height);
	}
}

int main(int count, char **arguments) {
	if (!Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	const int result = doctest::Context(count, arguments).run();
	Scintilla_ReleaseResources();
	return result;
}

TEST_CASE("検索の欄では、知らせがなくても、候補の一覧を出し、消す") {
	const Painter painter;
	Parent parent;
	const Candidates body(parent.hwnd, painter);
	const Parent screen;		// ファイルを開く画面の代わり
	WNDCLASSW kind = {};
	kind.lpfnWndProc = DefWindowProcW;
	kind.hInstance = GetModuleHandleW(nullptr);
	kind.lpszClassName = L"DirectUIHWND";
	RegisterClassW(&kind);
	const HWND field = CreateWindowExW(0, kind.lpszClassName, L"", WS_CHILD | WS_VISIBLE, 300, 0, 300, 30, screen.hwnd, nullptr, kind.hInstance, nullptr);
	const DialogCandidates watching(body);
	SetForegroundWindow(screen.hwnd);
	SetFocus(field);
	REQUIRE(GetFocus() == field);
	const Candidates *const list = Candidates::Of(field);
	REQUIRE(list);
	const auto shown = [&] {
		Pump(150);
		return IsWindowVisible(list->Window()) ? list->Shown().items : std::vector<std::wstring>();
	};
	// 塗ってある行の番号。なければ -1
	const auto painted = [&] {
		for (int i = 0; i < static_cast<int>(list->Shown().items.size()); i++) {
			if (Pixel(*list, 3, Scale(list->Window(), 11 + i * 45 / 2)) == Bgr(colors.selection)) {
				return i;
			}
		}
		return -1;
	};
	const std::vector<std::wstring> words = { L"記者", L"貴社", L"汽車" };
	CHECK(shown().empty());
	Offer(field, words);			// 打っている間の予測。まだ、どれも選ばれていない
	CHECK(shown() == words);
	CHECK(painted() == -1);
	Offer(field, {});
	CHECK(shown().empty());
	Offer(field, words, 1);			// 変換して、2つ目を選んだ
	CHECK(shown() == words);
	CHECK(painted() == 1);
	Offer(field, words);			// 1つ目へ戻った
	CHECK(shown() == words);
	CHECK(painted() == 0);
	Offer(field, {});
	CHECK(shown().empty());
	SetFocus(screen.hwnd);			// 欄を離れたら、もう見に行かない
	Offer(field, words);
	CHECK(shown().empty());
	Offer(field, {});
}
