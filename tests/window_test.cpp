// 本体の窓を作り、開く、書く、検索する、置き換える、保存する、閉じるを、通しで確かめる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "app/MainWindow.hpp"
#include "app/Resource.h"

#include <Scintilla.h>
#include <imm.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using codec::Encoding;
using codec::Eol;
using codec::Format;

namespace {

std::filesystem::path root;		// この検査だけで使うフォルダー
CaptureGuard *guard = nullptr;
CaptureGuard::Support support = CaptureGuard::CheckSupport();		// 隠せるかの判定の代わりに返すもの

// 隠せない環境のふりをする
struct Unsupported {
	explicit Unsupported(CaptureGuard::Support reason) { support = reason; }
	~Unsupported() { support = CaptureGuard::CheckSupport(); }
};

// 消さずに使い回すCOMの部品
template <typename First, typename... Rest>
struct Fake : First, Rest... {
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **object) override {
		*object = id == __uuidof(IUnknown) || id == __uuidof(First) ? static_cast<First *>(this) : nullptr;
		((id == __uuidof(Rest) ? void(*object = static_cast<Rest *>(this)) : void()), ...);
		return *object ? S_OK : E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
	ULONG STDMETHODCALLTYPE Release() override { return 1; }
};

struct Item : Fake<IShellItem> {
	std::wstring path;

	HRESULT STDMETHODCALLTYPE GetDisplayName(SIGDN kind, wchar_t **name) override {
		CHECK(kind == SIGDN_FILESYSPATH);
		*name = static_cast<wchar_t *>(CoTaskMemAlloc((path.size() + 1) * sizeof(wchar_t)));
		std::memcpy(*name, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE BindToHandler(IBindCtx *, REFGUID, REFIID, void **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetParent(IShellItem **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetAttributes(SFGAOF, SFGAOF *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE Compare(IShellItem *, SICHINTF, int *) override { return E_NOTIMPL; }
};

struct Items : Fake<IShellItemArray> {
	std::vector<Item> list;

	HRESULT STDMETHODCALLTYPE GetCount(DWORD *count) override {
		*count = static_cast<DWORD>(list.size());
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetItemAt(DWORD index, IShellItem **item) override {
		*item = &list.at(index);
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE BindToHandler(IBindCtx *, REFGUID, REFIID, void **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetPropertyStore(GETPROPERTYSTOREFLAGS, REFIID, void **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetPropertyDescriptionList(REFPROPERTYKEY, REFIID, void **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetAttributes(SIATTRIBFLAGS, SFGAOF, SFGAOF *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE EnumItems(IEnumShellItems **) override { return E_NOTIMPL; }
};

// ファイルを選ぶ画面の代わり。人が選ぶ代わりに、決めておいた答えを返す
struct Dialog : Fake<IFileOpenDialog, IFileSaveDialog, IFileDialogCustomize> {
	struct List {
		std::vector<std::wstring> items;
		DWORD selected = 0;
	};

	// 答え
	std::vector<std::wstring> paths;	// 空なら取りやめる
	std::wstring encoding;				// 空なら、最初に選ばれているもの
	std::wstring eol;
	std::function<void()> whileOpen;	// 画面を出している間に起こすこと
	// 渡されたもの
	int shown = 0;
	FILEOPENDIALOGOPTIONS options = 0;
	std::wstring name;
	List lists[2];						// 文字コード、改行コード
	Items results;

	void Reset() {
		paths.clear();
		encoding.clear();
		eol.clear();
		whileOpen = nullptr;
		shown = 0;
	}
	std::vector<std::wstring> Shown(size_t list) const {
		return lists[list].items;
	}
	std::wstring Selected(size_t list) const {
		return lists[list].items.at(lists[list].selected);
	}

	HRESULT STDMETHODCALLTYPE Show(HWND owner) override {
		shown++;
		EnableWindow(owner, FALSE);
		if (whileOpen) {
			whileOpen();
		}
		EnableWindow(owner, TRUE);
		results.list.clear();
		for (const std::wstring &each : paths) {
			results.list.emplace_back().path = each;
		}
		return paths.empty() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetResult(IShellItem **item) override { return results.GetItemAt(0, item); }
	HRESULT STDMETHODCALLTYPE GetResults(IShellItemArray **items) override {
		*items = &results;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetOptions(FILEOPENDIALOGOPTIONS *value) override {
		*value = options;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE SetOptions(FILEOPENDIALOGOPTIONS value) override {
		options = value;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE SetFileName(const wchar_t *value) override {
		name = value;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE AddComboBox(DWORD id) override {
		lists[id - 1] = {};
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE AddControlItem(DWORD id, DWORD, const wchar_t *text) override {
		lists[id - 1].items.push_back(text);
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE SetSelectedControlItem(DWORD id, DWORD item) override {
		lists[id - 1].selected = item;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetSelectedControlItem(DWORD id, DWORD *item) override {
		const List &list = lists[id - 1];
		const std::wstring &wanted = id == 1 ? encoding : eol;
		*item = wanted.empty() ? list.selected
			: static_cast<DWORD>(std::find(list.items.begin(), list.items.end(), wanted) - list.items.begin());
		return S_OK;
	}

	HRESULT STDMETHODCALLTYPE SetFileTypes(UINT, const COMDLG_FILTERSPEC *) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE SetDefaultExtension(const wchar_t *) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE SetFolder(IShellItem *) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE StartVisualGroup(DWORD, const wchar_t *) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE EndVisualGroup() override { return S_OK; }

	// ここから下は使わない
	HRESULT STDMETHODCALLTYPE SetFileTypeIndex(UINT) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetFileTypeIndex(UINT *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE Advise(IFileDialogEvents *, DWORD *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE Unadvise(DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetDefaultFolder(IShellItem *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetFolder(IShellItem **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetCurrentSelection(IShellItem **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetFileName(wchar_t **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetTitle(const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetOkButtonLabel(const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetFileNameLabel(const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddPlace(IShellItem *, FDAP) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE Close(HRESULT) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetClientGuid(REFGUID) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE ClearClientData() override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetFilter(IShellItemFilter *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetSelectedItems(IShellItemArray **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetSaveAsItem(IShellItem *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetProperties(IPropertyStore *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetCollectedProperties(IPropertyDescriptionList *, BOOL) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetProperties(IPropertyStore **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE ApplyProperties(IShellItem *, IPropertyStore *, HWND, IFileOperationProgressSink *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE EnableOpenDropDown(DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddMenu(DWORD, const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddPushButton(DWORD, const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddRadioButtonList(DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddCheckButton(DWORD, const wchar_t *, BOOL) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddEditBox(DWORD, const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddSeparator(DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE AddText(DWORD, const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetControlLabel(DWORD, const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetControlState(DWORD, CDCONTROLSTATEF *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetControlState(DWORD, CDCONTROLSTATEF) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetEditBoxText(DWORD, wchar_t **) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetEditBoxText(DWORD, const wchar_t *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetCheckButtonState(DWORD, BOOL *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetCheckButtonState(DWORD, BOOL) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE RemoveControlItem(DWORD, DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE RemoveAllControlItems(DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE GetControlItemState(DWORD, DWORD, CDCONTROLSTATEF *) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetControlItemState(DWORD, DWORD, CDCONTROLSTATEF) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE MakeProminent(DWORD) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE SetControlItemText(DWORD, DWORD, const wchar_t *) override { return E_NOTIMPL; }
} dialog;

// 登録しておくと、本体が画面を作ろうとしたときに、Windowsのものの代わりに使われる
struct DialogFactory : Fake<IClassFactory> {
	HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *, REFIID id, void **object) override { return dialog.QueryInterface(id, object); }
	HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

// エクスプローラーから落とされるもの。受け取った側が片付ける
WPARAM Dropped(const std::vector<std::wstring> &paths) {
	std::wstring names;
	for (const std::wstring &each : paths) {
		names += each + L'\0';
	}
	const size_t size = (names.size() + 1) * sizeof(wchar_t);
	const HGLOBAL memory = GlobalAlloc(GHND, sizeof(DROPFILES) + size);
	REQUIRE(memory);
	auto *const drop = static_cast<DROPFILES *>(GlobalLock(memory));
	drop->pFiles = sizeof(DROPFILES);
	drop->fWide = TRUE;
	std::memcpy(drop + 1, names.c_str(), size);
	GlobalUnlock(memory);
	return reinterpret_cast<WPARAM>(memory);
}

struct MenuItem {
	std::wstring text;		// 区切り線なら空
	bool enabled = false;
	bool checked = false;
};

std::vector<MenuItem> menuItems;

// text は、キーの名前を除いたもの
MenuItem Find(const std::vector<MenuItem> &items, const std::wstring &text) {
	const auto found = std::find_if(items.begin(), items.end(), [&](const MenuItem &each) { return each.text.substr(0, each.text.find(L'\t')) == text; });
	REQUIRE(found != items.end());
	return *found;
}

// このスレッドが出している窓
HWND FindShown(const wchar_t *className) {
	HWND found = nullptr;
	while ((found = FindWindowExW(nullptr, found, className, nullptr)) != nullptr) {
		if (GetWindowThreadProcessId(found, nullptr) == GetCurrentThreadId() && IsWindowVisible(found)) {
			break;
		}
	}
	return found;
}

// 出ているメニューの中身を控えて、閉じる
// 出ているメニューの項目を menuItems に入れる。まだ出ていなければ false
bool ReadMenu() {
	const HWND window = FindShown(L"#32768");
	if (!window) {
		return false;
	}
	constexpr UINT getMenu = 0x01E1;		// MN_GETHMENU
	const auto menu = reinterpret_cast<HMENU>(SendMessageW(window, getMenu, 0, 0));
	for (int i = 0; i < GetMenuItemCount(menu); i++) {
		wchar_t text[128] = L"";
		GetMenuStringW(menu, static_cast<UINT>(i), text, 128, MF_BYPOSITION);
		const UINT state = GetMenuState(menu, static_cast<UINT>(i), MF_BYPOSITION);
		menuItems.push_back({ text, !(state & MF_GRAYED), (state & MF_CHECKED) != 0 && (state & MF_POPUP) == 0 });
	}
	return true;
}

// 部品の窓。手前から
enum PartName { candidatePart, sheetPart, panelPart, findPart, conditionPart, noticePart, curtainPart, tabPart, statusPart, markPart };

RECT Outer(HWND hwnd) {
	RECT area = {};
	GetWindowRect(hwnd, &area);
	return area;
}

// 画面の左上から、96dpiでの場所と大きさ
RECT ScreenArea(int left, int top, int width, int height) {
	const auto scaled = [dpi = static_cast<int>(GetDpiForSystem())](int length) -> LONG { return MulDiv(length, dpi, 96); };
	return { scaled(left), scaled(top), scaled(left + width), scaled(top + height) };
}

// 大きさは96dpiでの値で覚えるので、拡大率によっては1画素ずれる
bool Same(const RECT &a, const RECT &b) {
	return std::max({ std::abs(a.left - b.left), std::abs(a.top - b.top), std::abs(a.right - b.right), std::abs(a.bottom - b.bottom) }) <= 1;
}

struct App {
	MainWindow window;
	const Painter painter;

	// settings は、設定ファイル。渡せば、窓の大きさはそのとおりにする
	explicit App(const std::filesystem::path &settings = {}) : window(GetModuleHandleW(nullptr), *guard, settings.wstring()) {
		REQUIRE(window.Window());
		dialog.Reset();
		guard->SetHidden(true);
		window.Show(SW_SHOWNORMAL);
		SetForegroundWindow(window.Window());
		if (settings.empty()) {
			Resize(960, 500);
		}
		Pump();
		if (Covered()) {		// 隠せない環境。本文を出さずに尋ねてくる
			CHECK_FALSE(IsWindowVisible(window.Current().Window()));
			PressCurtain(1);
		}
	}

	void Resize(int width, int height) {
		RECT outer = {};
		RECT client = {};
		GetWindowRect(window.Window(), &outer);
		GetClientRect(window.Window(), &client);
		SetWindowPos(window.Window(), nullptr, 0, 0, outer.right - outer.left - client.right + Scale(window.Window(), width),
			outer.bottom - outer.top - client.bottom + Scale(window.Window(), height), SWP_NOZORDER);
	}
	// 投げられたメッセージを、本体と同じように配る。閉じて終わる印が来たら true
	bool Pump() {
		bool quit = false;
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			quit = quit || message.message == WM_QUIT;
			if (!window.Translate(message)) {
				TranslateMessage(&message);
				DispatchMessageW(&message);
			}
		}
		return quit;
	}

	void Run(Command command) {
		SendMessageW(window.Window(), WM_COMMAND, static_cast<WPARAM>(command), 0);
		Pump();
	}
	void Key(WPARAM key, bool ctrl = false, bool shift = false, bool alt = false) {
		BYTE before[256] = {};
		GetKeyboardState(before);
		BYTE state[256] = {};
		state[VK_CONTROL] = ctrl ? 0x80 : 0;
		state[VK_SHIFT] = shift ? 0x80 : 0;
		state[VK_MENU] = alt ? 0x80 : 0;
		SetKeyboardState(state);
		MSG message = {};
		message.hwnd = GetFocus();
		message.message = key == VK_F10 ? WM_SYSKEYDOWN : WM_KEYDOWN;
		message.wParam = key;
		message.lParam = 1;
		if (!window.Translate(message)) {
			SendMessageW(message.hwnd, message.message, key, message.lParam);
			SendMessageW(GetFocus(), WM_KEYUP, key, static_cast<LPARAM>(0xC0000001));
		}
		SetKeyboardState(before);
		Pump();
	}
	void Type(const wchar_t *text) {
		for (; *text; text++) {
			if (*text == L'\n') {
				Key(VK_RETURN);
			} else {
				SendMessageW(GetFocus(), WM_CHAR, static_cast<WPARAM>(*text), 1);
			}
		}
	}
	std::string Text() const {
		std::string text(static_cast<size_t>(window.Current().Send(SCI_GETLENGTH)), '\0');
		window.Current().Send(SCI_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
		return text;
	}

	HWND Part(PartName name) const {
		HWND found = nullptr;
		for (int i = 0; i <= name; i++) {
			found = FindWindowExW(window.Window(), found, L"Chamemoleon.Part", nullptr);
		}
		return found;
	}
	// その窓を動かしている部品
	template <typename T>
	const T &Owner(PartName name) const {
		return static_cast<const T &>(*reinterpret_cast<const ::Part *>(GetWindowLongPtrW(Part(name), GWLP_USERDATA)));
	}
	bool Asking() const { return IsWindowVisible(Part(sheetPart)) != FALSE; }
	bool Telling() const { return IsWindowVisible(Part(noticePart)) != FALSE; }
	std::string Told() const { return Telling() ? Utf8(Owner<Notice>(noticePart).Shown()) : std::string(); }	// 出ているお知らせ
	RECT Area(HWND child) const {
		RECT area = {};
		GetWindowRect(child, &area);
		MapWindowPoints(nullptr, window.Window(), reinterpret_cast<POINT *>(&area), 2);
		return area;
	}
	LONG Height(PartName part) const {
		const RECT area = Area(Part(part));
		return area.bottom - area.top;
	}
	// 確認の面のボタン。最初は1つ目にいる
	void Answer(int button) {
		REQUIRE(Asking());
		for (int i = 0; i < button; i++) {
			Key(VK_TAB);
		}
		Key(VK_SPACE);
	}
	// 目を押す。0は見えない、1は見える
	void PressEye(int eye) {
		Click(Part(panelPart), EyeAt(eye));
	}
	// パネルのボタン。「調整」のほかは、どの幅でも同じ所にある
	void PressPanel(int x) {
		Click(Part(panelPart), MAKELPARAM(Scale(window.Window(), x), Scale(window.Window(), 20)));
	}
	void Pin() {
		Key('P', true, true);
		Pump();
	}
	void Wheel(WORD keys, int steps) {
		SendMessageW(window.Current().Window(), WM_MOUSEWHEEL, MAKEWPARAM(keys, steps * WHEEL_DELTA), 0);
	}
	void Move(const RECT &area) {
		SetWindowPos(window.Window(), nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOZORDER | SWP_NOACTIVATE);
		Pump();
	}
	void Wait(DWORD milliseconds) {
		for (const DWORD begun = GetTickCount(); GetTickCount() - begun < milliseconds; Sleep(1)) {
			Pump();
		}
	}
	bool Playing() const { return IsWindowVisible(Part(markPart)) != FALSE; }
	int Top() const { return static_cast<int>(window.Current().Send(SCI_DOCLINEFROMVISIBLE, static_cast<WPARAM>(window.Current().Send(SCI_GETFIRSTVISIBLELINE)))); }
	int Opacity() const {
		BYTE value = 0;
		GetLayeredWindowAttributes(window.Window(), nullptr, &value, nullptr);
		return value;
	}
	int TextSize() const { return static_cast<int>(window.Current().Send(SCI_STYLEGETSIZEFRACTIONAL, STYLE_DEFAULT)) / (11 * SC_FONT_SIZE_MULTIPLIER / 100); }
	// 目に乗せたときの説明
	std::string EyeTip(int eye) {
		SendMessageW(Part(panelPart), WM_MOUSEMOVE, 0, EyeAt(eye));
		SendMessageW(Part(panelPart), WM_MOUSEHOVER, 0, EyeAt(eye));
		const std::string tip = Told();
		SendMessageW(Part(panelPart), WM_MOUSELEAVE, 0, 0);
		return tip;
	}
	LPARAM EyeAt(int eye) const {
		return MAKELPARAM(Scale(window.Window(), 58 + eye * 28), Scale(window.Window(), 20));
	}
	// 1行に収まっているお知らせのボタン
	LPARAM NoticeAt(PartName part, const wchar_t *text, const std::vector<std::wstring> &buttons, size_t index) {
		REQUIRE(IsWindowVisible(Part(part)));
		CHECK(Owner<Notice>(part).Shown() == text);
		CHECK(Height(part) == Scale(window.Window(), Notice::height));
		const D2D1_RECT_F area = painter.Buttons(buttons, { 12 + painter.Width(text) + 6, 0, 10000, 0 }, 22, 6)[index];
		return MAKELPARAM(Scale(window.Window(), static_cast<int>(area.left) + 4), Scale(window.Window(), 14));
	}
	void PressNotice(const wchar_t *text, const std::vector<std::wstring> &buttons, size_t index) {
		Click(Part(noticePart), NoticeAt(noticePart, text, buttons, index));
	}
	// 隠せない間、本文の代わりに出る知らせ。ボタンの0は閉じる、1は見える状態で開く
	bool Covered() const { return IsWindowVisible(Part(curtainPart)) != FALSE; }
	LPARAM CurtainAt(size_t button) {
		return NoticeAt(curtainPart, L"この環境では、相手から見えないようにできません", { L"閉じる", L"見える状態で開く" }, button);
	}
	void PressCurtain(size_t button) {
		Click(Part(curtainPart), CurtainAt(button));
	}
	// 画面の構成が変わったと知らせる
	void ChangeDisplay() {
		SendMessageW(window.Window(), WM_DISPLAYCHANGE, 32, MAKELPARAM(1024, 768));
		Pump();
	}
	// wait が false なら、描くまでを測れるよう、後から少しずつ進む処理を待たない
	void Click(HWND target, LPARAM at, bool wait = true) {
		MSG message = {};
		message.hwnd = target;
		message.message = WM_LBUTTONDOWN;
		message.wParam = MK_LBUTTON;
		message.lParam = at;
		if (!window.Translate(message)) {
			SendMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, at);
			SendMessageW(target, WM_LBUTTONUP, 0, at);
		}
		if (wait) {
			Pump();
		}
	}

	// 検索と置換の帯
	const FindBar &Bar() const { return Owner<FindBar>(findPart); }
	HWND SearchField() const { return FindWindowExW(Part(findPart), nullptr, L"Scintilla", nullptr); }
	HWND ReplacementField() const { return FindWindowExW(Part(findPart), SearchField(), L"Scintilla", nullptr); }
	FindLayout Places() const {
		RECT client = {};
		GetClientRect(Part(findPart), &client);
		FindLayout layout;
		layout.Arrange(Unscale(Part(findPart), client.right));
		return layout;
	}
	void Press(const FindLayout::Area &button, bool wait = true) {
		const HWND bar = Part(findPart);
		REQUIRE(IsWindowVisible(bar));
		Click(bar, MAKELPARAM(Scale(bar, static_cast<int>(button.left + button.right) / 2), Scale(bar, static_cast<int>(button.top + button.bottom) / 2)), wait);
	}
	void PressRegex() { Press(Places().conditions.at(2)); }
	void PressScope() { Press(Places().conditions.at(3)); }
	void ReplaceAll() { Press(Places().replaceAll); }
	// 前の中身と入れ替える
	void Fill(HWND field, const wchar_t *text) {
		SetFocus(field);
		Key('A', true);
		Key(VK_BACK);
		Type(text);
		Pump();
	}
	void FillSearch(const wchar_t *text) { Fill(SearchField(), text); }
	void FillReplacement(const wchar_t *text) { Fill(ReplacementField(), text); }

	// 条件が成り立つまで、時計を動かしながら待つ
	bool WaitFor(const std::function<bool()> &condition, DWORD longest = 30000) {
		const ULONGLONG end = GetTickCount64() + longest;
		while (!condition()) {
			if (GetTickCount64() > end) {
				return false;
			}
			MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
			Pump();
		}
		return true;
	}
	std::string Count() const { return Utf8(Bar().Count()); }
	// 数え直すのを待って、件数を確かめる
	void CheckCount(const std::string &expected) {
		WaitFor([&] { return Count() == expected; });
		CHECK(Count() == expected);
	}
	void Select(LRESULT anchor, LRESULT caret) const {
		window.Current().Send(SCI_SETSEL, static_cast<WPARAM>(anchor), caret);
	}
	std::string Selected() const {
		const Document &document = window.Current();
		const LRESULT start = document.Send(SCI_GETSELECTIONSTART);
		return Text().substr(static_cast<size_t>(start), static_cast<size_t>(document.Send(SCI_GETSELECTIONEND) - start));
	}
	// 塗られている所の数
	int Painted(const Document &document, int indicator) const {
		int count = 0;
		LRESULT at = 0;
		for (const LRESULT length = document.Send(SCI_GETLENGTH); at < length;) {
			count += document.Send(SCI_INDICATORVALUEAT, static_cast<WPARAM>(indicator), at) ? 1 : 0;
			const LRESULT end = document.Send(SCI_INDICATOREND, static_cast<WPARAM>(indicator), at);
			if (end <= at) {
				break;
			}
			at = end;
		}
		return count;
	}
	std::vector<MenuItem> Menu(const std::function<void()> &open) {
		menuItems.clear();
		const UINT_PTR timer = SetTimer(nullptr, 0, 50, [](HWND, UINT, UINT_PTR id, DWORD) {
			if (ReadMenu()) {
				KillTimer(nullptr, id);
				EndMenu();
			}
		});
		open();
		KillTimer(nullptr, timer);
		Pump();
		return menuItems;
	}
	// 開くメニューで、その名前の項目を、キーで選ぶ。空なら、最初の項目
	void Choose(const wchar_t *text, const std::function<void()> &open) {
		static std::wstring wanted;
		wanted = text;
		menuItems.clear();
		const UINT_PTR timer = SetTimer(nullptr, 0, 50, [](HWND, UINT, UINT_PTR id, DWORD) {
			if (!ReadMenu()) {
				return;
			}
			KillTimer(nullptr, id);
			for (const MenuItem &each : menuItems) {
				if (!each.text.empty()) {		// 区切り線は、キーでは止まらない
					PostMessageW(GetForegroundWindow(), WM_KEYDOWN, VK_DOWN, 0);
				}
				if (wanted.empty() || each.text.substr(0, each.text.find(L'\t')) == wanted) {
					PostMessageW(GetForegroundWindow(), WM_KEYDOWN, VK_RETURN, 0);
					return;
				}
			}
			FAIL_CHECK("メニューに、その項目がない");
			EndMenu();
		});
		open();
		KillTimer(nullptr, timer);
		Pump();
	}

};

// ほかのアプリの代わり。別のスレッドの窓なので、手前にすると、キー入力はこちらに届かない
class OtherApp {
public:
	OtherApp() {
		const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		thread = std::thread([this, ready] {
			window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 100, nullptr, nullptr, nullptr, nullptr);
			SetEvent(ready);
			MSG message;
			while (IsWindow(window) && GetMessageW(&message, nullptr, 0, 0) > 0) {
				keys += message.message == WM_KEYDOWN;
				DispatchMessageW(&message);
			}
		});
		WaitForSingleObject(ready, INFINITE);
		CloseHandle(ready);
	}
	~OtherApp() {
		PostMessageW(window, WM_CLOSE, 0, 0);
		thread.join();
	}
	bool InFront() const { return GetForegroundWindow() == window; }
	std::atomic<int> keys = 0;		// 届いたキーの数
	// 手前にする。できない環境なら false
	bool Enter(App &app) {
		SetForegroundWindow(window);
		app.Wait(50);
		CHECK_MESSAGE((InFront() || !GetEnvironmentVariableW(L"GITHUB_ACTIONS", nullptr, 0)), "手前に出られないので、調べられない");
		return InFront();
	}

private:
	HWND window = nullptr;
	std::thread thread;
};

void WriteBytes(const std::filesystem::path &path, const std::string &bytes) {
	std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string ReadBytes(const std::filesystem::path &path) {
	std::ifstream file(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(file), {} };
}

std::filesystem::path NewFolder(const wchar_t *name) {
	const auto folder = root / name;
	std::filesystem::create_directories(folder);
	return folder;
}

// 名前のついたファイルを作り、その場所を返す
std::vector<std::wstring> NewFiles(const std::filesystem::path &folder, int count) {
	std::vector<std::wstring> paths;
	for (int i = 1; i <= count; i++) {
		const auto path = folder / (L"2026-12-25_定例会議の進め方_" + std::to_wstring(i) + L".txt");
		WriteBytes(path, "file " + std::to_string(i));
		paths.push_back(path.wstring());
	}
	return paths;
}

constexpr wchar_t readOnly[] = L"文字コードを判別できないため、読み取り専用で開きました";

// 日本語入力の代わりに、変換中の文字を入れる。入らなければ false
bool Compose(HWND window, std::wstring text) {
	if (const HIMC context = ImmGetContext(window)) {
		ImmSetOpenStatus(context, TRUE);
		ImmSetCompositionStringW(context, SCS_SETSTR, text.data(), static_cast<DWORD>(text.size() * sizeof(wchar_t)), nullptr, 0);
		ImmReleaseContext(window, context);
	}
	return SendMessageW(window, SCI_GETUNDOTENTATIVE, 0, 0) >= 0;
}

// 変換中の文字があれば、確定する
void Commit(HWND window) {
	const HIMC context = ImmGetContext(window);
	ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
	ImmReleaseContext(window, context);
}

}

TEST_CASE("最初は、画面の中央に、空の無題が1つ") {
	const MainWindow window(GetModuleHandleW(nullptr), *guard);
	const HWND hwnd = window.Window();
	REQUIRE(hwnd);
	CHECK_FALSE(IsWindowVisible(hwnd));
	CHECK(window.Count() == 1);
	CHECK(window.Current().Blank());
	wchar_t title[32] = L"";
	GetWindowTextW(hwnd, title, 32);
	CHECK(std::wstring(title) == L"Chamemoleon");

	MONITORINFO monitor = {};
	monitor.cbSize = sizeof monitor;
	GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
	const RECT &work = monitor.rcWork;
	RECT outer = {};
	RECT client = {};
	GetWindowRect(hwnd, &outer);
	GetClientRect(hwnd, &client);
	CHECK((client.right == Scale(hwnd, 960) || outer.right - outer.left == work.right - work.left));
	CHECK((client.bottom == Scale(hwnd, 700) || outer.bottom - outer.top == work.bottom - work.top));
	CHECK(std::abs((outer.left - work.left) - (work.right - outer.right)) <= 1);
	CHECK(std::abs((outer.top - work.top) - (work.bottom - outer.bottom)) <= 1);
}

TEST_CASE("タブをいくつ開いても、段は増えず、本文の上端は動かない。どの幅でも見切れない") {
	App app;
	const HWND hwnd = app.window.Window();
	const auto check = [&](LONG tabs, LONG find = 0) {		// タブの段と、検索と置換の帯の高さ
		const int border = Scale(hwnd, 4);
		for (const auto &[width, height] : { SIZE{ 240, 200 }, SIZE{ 420, 600 }, SIZE{ 960, 500 }, SIZE{ 100, 50 } }) {
			CAPTURE(width);
			app.Resize(width, height);
			RECT client = {};
			GetClientRect(hwnd, &client);
			CHECK(client.right == Scale(hwnd, std::max<int>(width, 240)));	// これより小さくはならない
			CHECK(client.bottom == Scale(hwnd, std::max<int>(height, 200)));
			const RECT body = app.Area(app.window.Current().Window());
			const LONG top = Scale(hwnd, Panel::height);
			CHECK(body.top == top + tabs + find + Scale(hwnd, 9));
			CHECK(body.left == border);
			CHECK(body.right == client.right - border);
			CHECK(body.bottom == client.bottom - Scale(hwnd, StatusBar::height) - border);
			const RECT status = app.Area(app.Part(statusPart));
			CHECK(status.top == client.bottom - Scale(hwnd, StatusBar::height));
			CHECK(status.right == client.right);
			CHECK(app.window.Current().Send(SCI_LINESONSCREEN) >= 1);
			if (tabs > 0) {
				const RECT area = app.Area(app.Part(tabPart));
				CHECK((area.left == 0 && area.top == top && area.right == client.right && area.bottom == top + tabs));
			}
			if (find > 0) {
				const RECT area = app.Area(app.Part(findPart));
				CHECK((area.left == 0 && area.top == top + tabs && area.right == client.right && area.bottom == top + tabs + find));
				CHECK(app.Places().close.right <= Unscale(hwnd, client.right));
				CHECK(app.Places().replaceAll.right <= Unscale(hwnd, client.right));
			}
		}
	};
	check(0);
	CHECK_FALSE(IsWindowVisible(app.Part(tabPart)));

	const auto paths = NewFiles(NewFolder(L"tabs"), 40);
	const LONG tabs = Scale(hwnd, TabBar::height);
	app.window.Open({ paths[0], paths[1] });
	CHECK(app.window.Count() == 2);		// 空の無題は、最初のファイルに使われる
	CHECK(IsWindowVisible(app.Part(tabPart)));
	check(tabs);
	app.window.Open({ paths.begin() + 2, paths.begin() + 10 });
	CHECK(app.window.Count() == 10);
	check(tabs);
	app.window.Open({ paths.begin() + 10, paths.end() });
	CHECK(app.window.Count() == 40);
	check(tabs);
	app.Key('F', true);
	check(tabs, Scale(hwnd, FindBar::height));
	app.Key('R', true);
	check(tabs, Scale(hwnd, FindBar::tall));
	app.Key(VK_ESCAPE);
	check(tabs);

	// 見えている本文は、今のタブのものだけ
	int visible = 0;
	for (HWND child = nullptr; (child = FindWindowExW(hwnd, child, L"Scintilla", nullptr)) != nullptr;) {
		visible += IsWindowVisible(child) ? 1 : 0;
	}
	CHECK(visible == 1);
	CHECK(IsWindowVisible(app.window.Current().Window()));

	while (app.window.Count() > 1) {
		app.Run(Command::CloseTab);
	}
	check(0);
}

TEST_CASE("拡大率が変わったら、渡された位置と大きさに合わせる") {
	App app;
	const HWND hwnd = app.window.Window();
	RECT area = {};
	GetWindowRect(hwnd, &area);
	area.right -= 100;
	area.bottom -= 50;
	const UINT dpi = GetDpiForWindow(hwnd);
	SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&area));
	RECT now = {};
	GetWindowRect(hwnd, &now);
	CHECK(EqualRect(&area, &now));
	RECT client = {};
	GetClientRect(hwnd, &client);
	CHECK(app.Area(app.Part(statusPart)).bottom == client.bottom);
	CHECK(app.Area(app.window.Current().Window()).right == client.right - Scale(hwnd, 4));
}

TEST_CASE("新規、入力、保存、閉じる、開くで、文字コードごとの内容が変わらない") {
	const auto folder = NewFolder(L"encodings");
	struct Case {
		const wchar_t *encoding;
		const wchar_t *eol;
		Format format;
		std::string start;		// ファイルの先頭のバイト
	};
	for (const Case &c : { Case{ L"UTF-8", L"CRLF", { Encoding::Utf8, false, Eol::CrLf }, "# \xE8\xA1\xA8" },
			Case{ L"UTF-16", L"LF", { Encoding::Utf16Le, true, Eol::Lf }, "\xFF\xFE#" },
			Case{ L"Shift_JIS", L"CRLF", { Encoding::ShiftJis, false, Eol::CrLf }, "# \x95\x5C" } }) {
		CAPTURE(static_cast<int>(c.format.encoding));
		App app;
		app.Type(L"# 表題\n・まず現状の課題を共有し、対応方針を相談する\n①～ｱｲｳ\tend");
		const std::string text = app.Text();
		CHECK(app.window.Current().Modified());

		const std::wstring path = (folder / (std::wstring(c.encoding) + L".txt")).wstring();
		dialog.paths = { path };
		dialog.encoding = c.encoding;
		dialog.eol = c.eol;
		app.Key('S', true);
		CHECK(dialog.shown == 1);
		CHECK((dialog.options & FOS_DONTADDTORECENT) != 0);
		CHECK(dialog.name == L"無題");
		CHECK(dialog.Shown(0) == std::vector<std::wstring>{ L"UTF-8", L"UTF-8（BOMあり）", L"UTF-16", L"Shift_JIS" });
		CHECK(dialog.Shown(1) == std::vector<std::wstring>{ L"CRLF", L"LF" });
		CHECK(dialog.Selected(0) == L"UTF-8");
		CHECK(dialog.Selected(1) == L"CRLF");
		CHECK_FALSE(app.window.Current().Modified());
		CHECK(app.window.Current().Path() == path);
		CHECK(app.window.Current().Format() == c.format);
		const std::string bytes = ReadBytes(path);
		CHECK(bytes.substr(0, c.start.size()) == c.start);

		// 2回目からは、聞かずに同じ書き方で保存する
		app.Key('S', true);
		CHECK(dialog.shown == 1);
		CHECK(ReadBytes(path) == bytes);

		app.Key('W', true);
		CHECK(app.window.Count() == 1);
		CHECK(app.window.Current().Blank());

		dialog.paths = { path };
		app.Key('O', true);
		CHECK(app.window.Count() == 1);
		CHECK((dialog.options & (FOS_DONTADDTORECENT | FOS_ALLOWMULTISELECT)) == (FOS_DONTADDTORECENT | FOS_ALLOWMULTISELECT));
		CHECK(app.window.Current().Format() == c.format);
		std::string expected = text;
		if (c.format.eol == Eol::Lf) {
			std::erase(expected, '\r');
		}
		CHECK(app.Text() == expected);
		app.Key('S', true);
		CHECK(ReadBytes(path) == bytes);
	}
}

TEST_CASE("一覧にない書き方のファイルは、名前を付けて保存でも、その書き方が最初に選ばれている") {
	const auto folder = NewFolder(L"other-format");
	WriteBytes(folder / L"a.csv", std::string("\xFE\xFF\0a\0\r", 6));
	App app;
	app.window.Open({ (folder / L"a.csv").wstring() });
	dialog.paths = { (folder / L"b.csv").wstring() };
	app.Key('S', true, true);
	CHECK(dialog.name == L"a.csv");
	CHECK(dialog.Selected(0) == L"UTF-16BE");
	CHECK(dialog.Selected(1) == L"CR");
	CHECK(ReadBytes(folder / L"b.csv") == ReadBytes(folder / L"a.csv"));
	CHECK(app.window.Current().Name() == L"b.csv");
}

TEST_CASE("未保存で閉じると、確かめる") {
	const auto folder = NewFolder(L"close");
	const auto path = folder / L"a.txt";
	WriteBytes(path, "a");
	App app;
	app.window.Open({ path.wstring() });
	const HWND hwnd = app.window.Window();
	const auto close = [&] {
		SendMessageW(hwnd, WM_CLOSE, 0, 0);
		REQUIRE(app.window.Window() == hwnd);
		CHECK(app.Asking());
	};
	app.Type(L"x");

	SUBCASE("保存して閉じる") {
		close();
		app.Answer(0);
		CHECK(app.window.Window() == nullptr);
		CHECK_FALSE(IsWindow(hwnd));
		CHECK(ReadBytes(path) == "xa");
	}
	SUBCASE("Enterは「保存して閉じる」。「やめる」にいるときは、何もしない") {
		close();
		app.Key(VK_TAB);
		app.Key(VK_TAB);
		app.Key(VK_RETURN);
		CHECK(app.window.Window() == hwnd);
		CHECK(ReadBytes(path) == "a");
		app.Key(VK_TAB);
		app.Key(VK_RETURN);
		CHECK(app.window.Window() == nullptr);
		CHECK(ReadBytes(path) == "xa");
	}
	SUBCASE("保存せずに閉じる") {
		close();
		app.Answer(1);
		CHECK(app.window.Window() == nullptr);
		CHECK(ReadBytes(path) == "a");
	}
	SUBCASE("やめる、Esc、面の外を押す") {
		close();
		app.Answer(2);
		CHECK_FALSE(app.Asking());
		CHECK(GetFocus() == app.window.Current().Window());

		close();
		app.Key(VK_ESCAPE);
		CHECK_FALSE(app.Asking());

		// 本文を押しても、面は残る。そこからのEscでも、面だけが閉じる
		close();
		const LPARAM at = MAKELPARAM(300, 200);
		SendMessageW(app.window.Current().Window(), WM_LBUTTONDOWN, MK_LBUTTON, at);
		SendMessageW(app.window.Current().Window(), WM_LBUTTONUP, 0, at);
		CHECK(app.Asking());
		CHECK(GetFocus() == app.window.Current().Window());
		app.Key(VK_ESCAPE);
		CHECK_FALSE(app.Asking());

		CHECK(app.window.Window() == hwnd);
		CHECK(app.window.Current().Modified());
		CHECK(app.Text() == "xa");
		CHECK(ReadBytes(path) == "a");
	}
	SUBCASE("確認を出したまま、ほかのタブに書いたら、確かめ直す") {
		const auto other = folder / L"b.txt";
		WriteBytes(other, "b");
		app.window.Open({ other.wstring() });
		SendMessageW(hwnd, WM_QUERYENDSESSION, 0, 0);
		SendMessageW(hwnd, WM_ENDSESSION, FALSE, 0);	// Windowsの終了を取りやめた
		SetFocus(app.window.Current().Window());
		app.Type(L"y");
		const auto answer = [&](int button) {
			SetFocus(app.Part(sheetPart));
			app.Answer(button);
		};
		SUBCASE("保存して閉じる") {
			answer(0);
			REQUIRE(app.window.Window() == hwnd);
			CHECK(ReadBytes(path) == "xa");
			CHECK(ReadBytes(other) == "b");
			answer(0);
			CHECK(ReadBytes(other) == "yb");
		}
		SUBCASE("保存せずに閉じる") {
			answer(1);
			REQUIRE(app.window.Window() == hwnd);
			SetFocus(app.window.Current().Window());
			app.Type(L"z");				// 確認に出したタブなら、書き足しても、もう聞かない
			answer(1);
			CHECK(ReadBytes(path) == "a");
			CHECK(ReadBytes(other) == "b");
		}
		CHECK(app.window.Window() == nullptr);
	}
	SUBCASE("最小化していれば、元に戻して確かめる") {
		ShowWindow(hwnd, SW_MINIMIZE);
		app.Pump();
		REQUIRE(IsIconic(hwnd));
		close();
		CHECK_FALSE(IsIconic(hwnd));
		app.Answer(0);
		CHECK(ReadBytes(path) == "xa");
	}
	SUBCASE("無題を保存して閉じるときに、場所を選ばなければ、閉じない") {
		app.Run(Command::New);
		app.Type(L"new");
		app.Key('W', true);
		app.Answer(0);
		CHECK(dialog.shown == 1);
		CHECK(app.window.Count() == 2);
		CHECK(app.Text() == "new");

		dialog.paths = { (folder / L"new.txt").wstring() };
		app.Key('W', true);
		app.Answer(0);
		CHECK(app.window.Count() == 1);
		CHECK(ReadBytes(folder / L"new.txt") == "new");
	}
	SUBCASE("保存できなければ、閉じずに知らせる") {
		app.window.Open({ (folder / L"ない" / L"b.txt").wstring() });	// フォルダーがない
		CHECK(app.window.Count() == 1);
		CHECK(app.Telling());
		app.window.Current().SetPath((folder / L"ない" / L"b.txt").wstring());
		close();
		app.Answer(0);
		CHECK(app.window.Window() == hwnd);
		CHECK(app.Telling());
		CHECK(app.window.Current().Modified());
	}
	SUBCASE("変更がなければ、聞かない") {
		app.Key('S', true);
		SendMessageW(hwnd, WM_CLOSE, 0, 0);
		CHECK(app.window.Window() == nullptr);
		CHECK(app.Pump());		// 終わる印が来ている
	}
}

TEST_CASE("閉じるときの確認に出すファイル名は3つまで。残りは数だけを出す") {
	App app;
	const auto paths = NewFiles(NewFolder(L"names"), 5);
	const int row = Scale(app.window.Window(), 20);
	std::vector<LONG> heights;
	for (const std::wstring &path : paths) {
		app.window.Open({ path });
		app.Type(L"x");
		SendMessageW(app.window.Window(), WM_CLOSE, 0, 0);
		REQUIRE(app.Asking());
		heights.push_back(app.Height(sheetPart) - (heights.empty() ? 0 : heights[0]));
	}
	CHECK(heights[1] == row);
	CHECK(heights[2] == row * 2);
	CHECK(heights[3] == row * 3);		// 「ほか1件」
	CHECK(heights[4] == row * 3);		// 「ほか2件」

	// いちばん小さい窓でも、ボタンまで収まる
	app.Resize(240, 200);
	RECT client = {};
	GetClientRect(app.window.Window(), &client);
	CHECK(app.Area(app.Part(sheetPart)).bottom <= client.bottom);
	app.Resize(960, 500);

	// 全部を保存してから閉じる
	app.Answer(0);
	CHECK(app.window.Window() == nullptr);
	for (int i = 1; i <= 5; i++) {
		CHECK(ReadBytes(paths[static_cast<size_t>(i) - 1]) == "xfile " + std::to_string(i));
	}
}

TEST_CASE("Windowsの終了を、未保存のものがあれば止める") {
	App app;
	const HWND hwnd = app.window.Window();
	CHECK(SendMessageW(hwnd, WM_QUERYENDSESSION, 0, 0) == TRUE);
	CHECK_FALSE(app.Asking());

	app.Type(L"x");
	CHECK(SendMessageW(hwnd, WM_QUERYENDSESSION, 0, 0) == FALSE);
	CHECK(app.Asking());
	const auto reason = [&] {
		wchar_t text[64] = L"";
		DWORD size = 64;
		return std::wstring(ShutdownBlockReasonQuery(hwnd, text, &size) ? text : L"");
	};
	const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;	// 理由を読む機能がない
	CHECK((wine || reason() == L"保存していない変更があります"));
	SendMessageW(hwnd, WM_ENDSESSION, FALSE, 0);
	CHECK((wine || reason().empty()));

	app.Answer(1);
	CHECK(app.window.Window() == nullptr);
}

TEST_CASE("ファイルを開く") {
	const auto folder = NewFolder(L"open");
	const auto paths = NewFiles(folder, 3);
	App app;

	SUBCASE("複数。まだないものは、その名前の新規にする") {
		const std::wstring missing = (folder / L"まだない.txt").wstring();
		app.window.Open({ paths[0], missing, paths[1] });
		CHECK(app.window.Count() == 3);
		CHECK(app.Text() == "file 2");
		app.Key(VK_TAB, true, true);
		CHECK(app.window.Current().Path() == missing);
		CHECK_FALSE(app.window.Current().Modified());
		CHECK_FALSE(std::filesystem::exists(missing));
		app.Type(L"new");
		app.Key('S', true);
		CHECK(dialog.shown == 0);
		CHECK(ReadBytes(missing) == "new");
	}
	SUBCASE("相対の名前は、今のフォルダーから探す") {
		wchar_t before[MAX_PATH] = L"";
		GetCurrentDirectoryW(MAX_PATH, before);
		SetCurrentDirectoryW(folder.c_str());
		app.window.Open({ std::filesystem::path(paths[0]).filename().wstring() });
		SetCurrentDirectoryW(before);
		CHECK(app.window.Current().Path() == paths[0]);
		CHECK(app.Text() == "file 1");
	}
	SUBCASE("同じファイルは、開いているタブへ移る") {
		app.window.Open(paths);
		app.Type(L"x");
		std::wstring upper = paths[2];
		CharUpperW(upper.data());
		app.window.Open({ paths[0] });
		CHECK(app.Text() == "file 1");
		app.window.Open({ upper });
		CHECK(app.window.Count() == 3);
		CHECK(app.Text() == "xfile 3");
	}
	SUBCASE("何か書いてある無題は、そのまま残す") {
		app.Type(L"memo");
		app.window.Open({ paths[0] });
		CHECK(app.window.Count() == 2);
		app.Key(VK_TAB, true);
		CHECK(app.Text() == "memo");
	}
	SUBCASE("続けて開くと、途中のものの知らせも残る") {
		app.window.Open({ folder.wstring(), paths[0] });
		CHECK(app.Telling());
		CHECK(app.window.Count() == 1);
		CHECK(app.Text() == "file 1");

		// 読めなかったことは、そのタブへ移ったときに知らせる
		const auto unknown = folder / L"unknown.txt";
		WriteBytes(unknown, "\xFF\xFE\x80");
		app.window.Open({ unknown.wstring(), paths[1] });
		CHECK_FALSE(app.Telling());
		app.Key(VK_TAB, true, true);
		REQUIRE_FALSE(app.window.Current().Exact());
		CHECK(app.Telling());
		app.window.Open({ unknown.wstring() });
		CHECK(app.Telling());
		app.Key(VK_TAB, true);
		CHECK_FALSE(app.Telling());
	}
	SUBCASE("開けなければ、タブを足さずに知らせる") {
		app.window.Open({ folder.wstring() });
		CHECK(app.Telling());
		CHECK(app.window.Count() == 1);
		CHECK(app.window.Current().Blank());
		app.window.Open({ paths[0], paths[1] });
		app.Key(VK_TAB, true);
		CHECK_FALSE(app.Telling());
		app.window.Open({ folder.wstring() });
		CHECK(app.Telling());
		CHECK(app.window.Count() == 2);
		CHECK(app.Text() == "file 1");
	}
}

TEST_CASE("落とされたファイルを開く") {
	const auto paths = NewFiles(NewFolder(L"drop"), 2);
	App app;
	const HWND hwnd = app.window.Window();
	CHECK((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_ACCEPTFILES) != 0);
	// 自分で受け取るものが中にあると、その上に落としたとき、本体に届かない
	EnumChildWindows(hwnd, [](HWND child, LPARAM) {
		CHECK(GetPropW(child, L"OleDropTargetInterface") == nullptr);
		CHECK((GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_ACCEPTFILES) == 0);
		return TRUE;
	}, 0);
	SendMessageW(hwnd, WM_DROPFILES, Dropped(paths), 0);
	CHECK(app.window.Count() == 2);
	CHECK(app.window.Current().Path() == paths[1]);
	SendMessageW(hwnd, WM_DROPFILES, Dropped({ paths[0] }), 0);
	CHECK(app.window.Count() == 2);
	CHECK(app.window.Current().Path() == paths[0]);
}

TEST_CASE("キーの割り当て") {
	App app;
	Document *const first = &app.window.Current();
	app.Key('N', true);
	app.Key('N', true);
	CHECK(app.window.Count() == 3);
	Document *const last = &app.window.Current();
	app.Key(VK_TAB, true);
	CHECK(&app.window.Current() == first);
	app.Key(VK_TAB, true, true);
	CHECK(&app.window.Current() == last);
	app.Key(VK_F4, true);
	CHECK(app.window.Count() == 2);
	app.Key('W', true);
	CHECK(app.window.Count() == 1);
	CHECK(&app.window.Current() == first);
	CHECK(GetFocus() == first->Window());

	// 元に戻す、切り貼り
	app.Type(L"ab");
	app.Key('Z', true);
	CHECK(app.Text().empty());
	app.Key('Y', true);
	CHECK(app.Text() == "ab");
	app.Key('A', true);
	app.Key('X', true);
	CHECK(app.Text().empty());
	app.Key('V', true);
	app.Key('V', true);
	CHECK(app.Text() == "abab");

	// 使わないキーでは、何も変わらない
	for (const char key : std::string("BDKLMPQTU")) {
		CAPTURE(key);
		app.Key(static_cast<WPARAM>(key), true);
		CHECK(app.Text() == "abab");
		CHECK(app.window.Count() == 1);
		CHECK_FALSE(app.Asking());
	}
	CHECK(dialog.shown == 0);
	app.Key('S', true, true);
	CHECK(dialog.shown == 1);
	app.Key('O', true);
	CHECK(dialog.shown == 2);

	const auto wheel = [&](int delta, WPARAM keys) { SendMessageW(first->Window(), WM_MOUSEWHEEL, MAKEWPARAM(keys, delta), 0); };
	const auto size = [&] { return app.window.Current().Send(SCI_STYLEGETSIZEFRACTIONAL, STYLE_DEFAULT) / 11; };
	wheel(WHEEL_DELTA, MK_CONTROL);
	CHECK(size() == 110);
	wheel(-WHEEL_DELTA / 2, MK_CONTROL);
	CHECK(size() == 110);
	wheel(-WHEEL_DELTA / 2, MK_CONTROL);
	CHECK(size() == 100);
	wheel(WHEEL_DELTA * 100, MK_CONTROL);
	CHECK(size() == 400);
	wheel(WHEEL_DELTA, MK_CONTROL | MK_SHIFT);
	app.Key('N', true);
	CHECK(size() == 400);		// 文字サイズは、すべてのタブで共通
	wheel(-WHEEL_DELTA * 100, MK_CONTROL);
	CHECK(size() == 50);
	app.Key('0', true);
	CHECK(size() == 100);
	app.Key(VK_TAB, true);
	CHECK(size() == 100);
}

TEST_CASE("行へ移動") {
	const auto path = NewFolder(L"line") / L"line.txt";
	std::string text;
	for (int i = 1; i <= 200; i++) {
		text += std::to_string(i) + "\n";
	}
	WriteBytes(path, text);
	App app;
	app.window.Open({ path.wstring() });
	for (const WPARAM key : { 'J', 'G' }) {
		app.Key(key, true);
		REQUIRE(app.Asking());
		app.Type(key == 'J' ? L"150" : L"999");
		app.Key(VK_RETURN);
		CHECK_FALSE(app.Asking());
		CHECK(app.window.Current().Line() == (key == 'J' ? 150 : 201));
		CHECK(GetFocus() == app.window.Current().Window());
	}
	app.Key('J', true);
	app.Key(VK_RETURN);
	CHECK(app.window.Current().Line() == 201);

	// 入力欄での切り貼りは、本文に効かない
	app.Key('J', true);
	app.Key('A', true);
	app.Key('X', true);
	app.Key('V', true);
	CHECK(app.Asking());
	app.Key(VK_ESCAPE);
	CHECK(app.Text() == text);

	// 検索の欄からでも、移ればすぐに書ける。やめれば、検索の欄に戻る
	app.Key('F', true);
	app.Key('J', true);
	app.Type(L"50");
	app.Key(VK_ESCAPE);
	CHECK(GetFocus() == app.SearchField());
	app.Key('J', true);
	app.Type(L"50");
	app.Key(VK_RETURN);
	CHECK(app.window.Current().Line() == 50);
	app.Type(L"x");
	CHECK(app.Text().find("\nx50\n") != std::string::npos);
}

TEST_CASE("表示の切り替え") {
	App app;
	const auto margin = [&] { return app.window.Current().Send(SCI_GETMARGINWIDTHN, 1); };
	app.window.Current().Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("a"));
	CHECK(app.window.Current().Send(SCI_GETWRAPMODE) == SC_WRAP_CHAR);
	CHECK(margin() > 0);
	app.Run(Command::Wrap);
	app.Run(Command::LineNumbers);
	app.Run(Command::New);
	CHECK(app.window.Current().Send(SCI_GETWRAPMODE) == SC_WRAP_NONE);
	CHECK(margin() == 0);

	const RECT before = app.Area(app.window.Current().Window());
	app.Run(Command::StatusBar);
	CHECK_FALSE(IsWindowVisible(app.Part(statusPart)));
	CHECK(app.Area(app.window.Current().Window()).bottom == before.bottom + Scale(app.window.Window(), StatusBar::height));
	app.Run(Command::StatusBar);
	CHECK(IsWindowVisible(app.Part(statusPart)));
	CHECK(app.Area(app.window.Current().Window()).bottom == before.bottom);
}

TEST_CASE("最前面にすると、見ながら話すための場所と見え方に変わり、戻すと元に戻る") {
	App app;
	app.Type(L"原稿");
	const HWND hwnd = app.window.Window();
	const auto check = [&](bool pinned, const RECT &area, int size, int opacity) {
		const auto ask = [&](UINT message, WPARAM wParam = 0) { return app.window.Current().Send(message, wParam); };
		CHECK(Topmost(hwnd) == pinned);
		CHECK(Same(Outer(hwnd), area));
		CHECK(app.TextSize() == size);
		CHECK(app.Opacity() == opacity);
		CHECK((ask(SCI_GETMARGINWIDTHN, 1) == 0) == pinned);
		CHECK((ask(SCI_GETELEMENTISSET, SC_ELEMENT_CARET_LINE_BACK) == 0) == pinned);
		CHECK(ask(SCI_GETCURSOR) == (pinned ? SC_CURSORARROW : SC_CURSORNORMAL));
		CHECK((IsWindowVisible(app.Part(statusPart)) == 0) == pinned);
	};
	const RECT edit = Outer(hwnd);
	app.Wheel(MK_CONTROL | MK_SHIFT, 2);
	app.Wheel(MK_CONTROL, 1);
	check(false, edit, 110, 230);
	app.Pin();
	check(true, edit, 110, 230);				// 初めてなら、何も変えない

	const RECT cue = ScreenArea(30, 40, 440, 400);
	app.Move(cue);
	app.Wheel(MK_CONTROL, 2);
	app.Wheel(MK_CONTROL | MK_SHIFT, 3);
	check(true, cue, 130, 192);
	app.Pin();
	check(false, edit, 110, 230);
	app.Pin();
	check(true, cue, 130, 192);
	app.Run(Command::New);						// 新しいタブにも当てる
	check(true, cue, 130, 192);
	app.Run(Command::PreviousTab);
	app.Pin();
	check(false, edit, 110, 230);
	CHECK(app.Text() == "原稿");
}

TEST_CASE("最大化したまま、初めて最前面にしたら、画面の右に寄せる") {
	App app;
	const HWND hwnd = app.window.Window();
	const RECT before = Outer(hwnd);
	const auto pin = [&] { SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::Pin), 0); };	// メッセージを回すと、Wineでは、勝手に最大化が解ける
	ShowWindow(hwnd, SW_MAXIMIZE);
	const RECT large = Outer(hwnd);
	pin();
	CHECK_FALSE(IsZoomed(hwnd));
	RECT client = {};
	GetClientRect(hwnd, &client);
	CHECK(client.right == Scale(hwnd, 420));
	RECT work = {};
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	const RECT cue = Outer(hwnd);
	CHECK(cue.right == work.right);
	CHECK((client.bottom == Scale(hwnd, 600) || cue.bottom - cue.top >= work.bottom - work.top));		// 画面が低ければ、入るだけ
	pin();
	CHECK(IsZoomed(hwnd));
	CHECK(Same(Outer(hwnd), large));
	pin();
	CHECK(Same(Outer(hwnd), cue));
	pin();
	ShowWindow(hwnd, SW_RESTORE);
	CHECK(Same(Outer(hwnd), before));
}

TEST_CASE("最前面の間は、部品を押しても、使っているアプリからキー入力を奪わない") {
	App app;
	const HWND hwnd = app.window.Window();
	app.Run(Command::Find);
	const auto press = [&](HWND window) { return SendMessageW(window, WM_MOUSEACTIVATE, reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN)); };
	for (const bool pinned : { false, true }) {
		if (pinned) {
			app.Pin();
		}
		for (const PartName part : { sheetPart, panelPart, findPart, noticePart, tabPart }) {
			CHECK(press(app.Part(part)) == (pinned ? MA_NOACTIVATE : MA_ACTIVATE));
		}
		CHECK(press(app.window.Current().Window()) == MA_ACTIVATE);
		CHECK(press(app.SearchField()) == MA_ACTIVATE);
	}
	app.Key(VK_ESCAPE);

	// メニューと面は、手前に出ないと、閉じられず、キーも届かない。済んだら、使っていたアプリに返す
	app.Resize(240, 300);
	OtherApp other;
	if (!other.Enter(app)) {
		return;
	}
	const auto menu = [&] { app.PressPanel(20); };
	CHECK(app.Menu(menu).size() > 10);
	CHECK(other.InFront());
	app.Choose(L"折り返し", menu);
	CHECK(app.window.Current().Send(SCI_GETWRAPMODE) == SC_WRAP_NONE);
	CHECK(other.InFront());
	app.Choose(L"行へ移動…", menu);
	CHECK(app.Asking());
	CHECK(GetForegroundWindow() == hwnd);
	app.Key(VK_ESCAPE);
	CHECK_FALSE(app.Asking());
	CHECK(other.InFront());

	// 新規と検索を選んだら、続けて打てるように、手前のままにする
	app.Choose(L"新規", menu);
	CHECK(app.window.Count() == 2);
	CHECK(GetFocus() == app.window.Current().Window());
	CHECK(GetForegroundWindow() == hwnd);
	app.Type(L"x");
	REQUIRE(other.Enter(app));
	app.Choose(L"検索", menu);
	CHECK(app.Bar().IsOpen());
	CHECK(GetFocus() == app.SearchField());
	CHECK(GetForegroundWindow() == hwnd);
	REQUIRE(other.Enter(app));
	CHECK(app.Menu(menu).size() > 10);
	CHECK(other.InFront());
	SetForegroundWindow(hwnd);
	app.Key(VK_ESCAPE);
	CHECK(GetFocus() == app.window.Current().Window());
	REQUIRE(other.Enter(app));

	// 未保存のタブを閉じるときの確認
	const auto tab = [&](UINT message, int x) { SendMessageW(app.Part(tabPart), message, 0, MAKELPARAM(Scale(hwnd, x), Scale(hwnd, 14))); };
	tab(WM_MBUTTONDOWN, 150);
	tab(WM_MBUTTONUP, 150);
	CHECK(app.Asking());
	CHECK(GetForegroundWindow() == hwnd);
	app.Answer(1);
	CHECK(app.window.Count() == 1);
	CHECK(other.InFront());

	// 隠れたタブの一覧
	for (int i = 0; i < 5; i++) {
		app.Run(Command::New);
	}
	REQUIRE(other.Enter(app));
	const Document *const last = &app.window.Current();
	app.Choose(L"", [&] {
		tab(WM_LBUTTONDOWN, 224);
		tab(WM_LBUTTONUP, 224);
	});
	CHECK(&app.window.Current() != last);
	CHECK(other.InFront());
}

TEST_CASE("狭い窓でも、パネルから、最前面と先頭への移動ができる") {
	App app;
	const HWND hwnd = app.window.Window();
	std::string text;
	for (int i = 0; i < 100; i++) {
		text += "line\n";
	}
	app.window.Current().Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
	app.window.Current().Send(SCI_SETFIRSTVISIBLELINE, 50);
	app.Resize(240, 300);
	app.PressPanel(188);
	CHECK(app.window.Current().Send(SCI_GETFIRSTVISIBLELINE) == 0);
	app.PressPanel(124);
	CHECK(Topmost(hwnd));
	app.PressPanel(220);		// 調整
	CHECK(app.Height(panelPart) == Scale(hwnd, 140));
	app.Key(VK_ESCAPE);
	CHECK(app.Height(panelPart) == Scale(hwnd, 40));
	app.PressPanel(220);
	app.Click(app.Part(panelPart), MAKELPARAM(Scale(hwnd, 150), Scale(hwnd, 118)));		// 透明度の溝
	CHECK(app.Opacity() < 255);
	app.PressPanel(124);
	CHECK_FALSE(Topmost(hwnd));
	CHECK(app.Opacity() == 255);
}

// 1行に「行 番号」を書いた本文。headings の行は見出しにする
std::string Script(int lines, std::initializer_list<int> headings) {
	std::string text;
	for (int i = 0; i < lines; i++) {
		text += (std::find(headings.begin(), headings.end(), i) == headings.end() ? "行 " : "# 見出し ") + std::to_string(i) + "\n";
	}
	return text;
}

TEST_CASE("文字送りを、パネルとキーで始めて止める。打つ、タブを替える、最小化でも止まる") {
	App app;
	const HWND hwnd = app.window.Window();
	app.Resize(240, 300);
	app.window.Current().Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(100, {}).c_str()));
	app.window.Current().Send(SCI_GOTOPOS, 0);
	const auto play = [&] { app.Key('S', true, false, true); };
	CHECK_FALSE(app.Playing());
	app.PressPanel(156);
	CHECK(app.Playing());
	app.PressPanel(156);
	CHECK_FALSE(app.Playing());

	play();
	CHECK(app.Playing());
	const std::string before = app.Text();
	app.Type(L"x");
	CHECK_FALSE(app.Playing());
	CHECK(app.Text() == "x" + before);
	play();
	app.Run(Command::Undo);
	CHECK_FALSE(app.Playing());
	CHECK(app.Text() == before);

	play();
	app.Run(Command::New);
	CHECK_FALSE(app.Playing());
	app.Run(Command::NextTab);
	play();
	CHECK(app.Playing());
	SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::Minimize), 0);
	CHECK(IsIconic(hwnd));
	CHECK_FALSE(app.Playing());
	SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::Minimize), 0);
	CHECK_FALSE(IsIconic(hwnd));
	CHECK(IsWindowVisible(hwnd));

	// 押し続けても、切り替わるのは1回だけ
	MSG held = {};
	held.hwnd = GetFocus();
	held.message = WM_KEYDOWN;
	held.wParam = 'S';
	held.lParam = 1 << 30 | 1;
	play();
	const bool playing = app.Playing();
	BYTE state[256] = {};
	state[VK_CONTROL] = state[VK_MENU] = 0x80;
	SetKeyboardState(state);
	app.window.Translate(held);
	state[VK_CONTROL] = state[VK_MENU] = 0;
	SetKeyboardState(state);
	CHECK(app.Playing() == playing);
}

TEST_CASE("文字送り中も、止めているときも、見出しと先頭へ移れる") {
	App app;
	app.Resize(420, 300);
	Document &document = app.window.Current();
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(100, { 10, 25, 60 }).c_str()));
	document.Send(SCI_GOTOPOS, 0);
	const auto key = [&](WPARAM letter) {
		app.Key(letter, true, false, true);
		return app.Top();
	};
	for (const bool playing : { false, true }) {
		if (playing) {
			key('S');
		}
		CHECK(app.Playing() == playing);
		CHECK(key('X') == 10);
		CHECK(key('X') == 25);
		CHECK(key('X') == 60);
		CHECK(key('X') == 60);		// もうない
		CHECK(key('W') == 25);
		document.Send(SCI_LINESCROLL, 0, 5);
		app.Wait(50);
		CHECK(key('W') == 25);		// 読んでいる所の見出しへ
		CHECK(key('W') == 10);
		CHECK(key('W') == 0);
		key('X');
		CHECK(key('Q') == 0);
	}
	CHECK(app.Playing());
	key('S');

	// 止めた後も、窓のいちばん上ではなく、読んでいた行から見て、次と前へ移る
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(100, { 21, 40 }).c_str()));
	document.Send(SCI_SETFIRSTVISIBLELINE, 24);
	key('S');
	document.Send(SCI_SETFIRSTVISIBLELINE, 20);		// 上へ戻すと、印は、窓の3分の1の所にとどまる
	app.Wait(50);
	key('S');
	CHECK(app.Top() == 20);
	CHECK(key('X') == 40);

	// まだ流していなくても、最後の見出しを、本文の上端まで上げる
	app.Run(Command::New);
	Document &fresh = app.window.Current();
	fresh.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(30, { 10, 28 }).c_str()));
	fresh.Send(SCI_GOTOPOS, 0);
	CHECK(key('X') == 10);
	CHECK(key('X') == 28);
	key('S');
	CHECK(app.Top() == 28);
	key('S');
	app.Run(Command::NextTab);

	// 見出しがなければ3行
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(("#x\n####### y\n" + Script(100, {})).c_str()));
	CHECK(key('X') == 3);
	CHECK(key('X') == 6);
	CHECK(key('W') == 3);
}

TEST_CASE("文字送り中の上下のキーは、読んでいる所から動かす。止めたら、カーソルもそこへ移す") {
	App app;
	app.Resize(420, 300);
	Document &document = app.window.Current();
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(200, {}).c_str()));
	document.Send(SCI_GOTOPOS, 0);
	app.Key('S', true, false, true);
	document.Send(SCI_SETFIRSTVISIBLELINE, 100);
	app.Wait(50);
	app.Key(VK_DOWN);
	CHECK(app.Top() == 101);
	app.Key(VK_UP);
	CHECK(app.Top() == 100);
	app.Key(VK_NEXT);
	const int page = app.Top();
	CHECK(page > 105);
	app.Key(VK_PRIOR);
	CHECK(app.Top() == 100);
	CHECK(app.Playing());
	app.Key('S', true, false, true);
	const int line = document.Line();
	CHECK(line > 100);
	CHECK(line < 106);
	app.Key(VK_DOWN);
	CHECK(document.Line() == line + 1);
	CHECK(app.Top() == 100);

	// 見えている所にカーソルがあれば、動かさない
	document.GoToLine(103);
	app.Key('S', true, false, true);
	app.Key('S', true, false, true);
	CHECK(document.Line() == 103);
}

TEST_CASE("最前面の間は、ほかのアプリを使っていても、キーが効く") {
	const auto file = NewFolder(L"hotkey") / L"a.ini";
	WriteBytes(file, "[key]\r\nfaster=F24\r\nslower=S\r\n[cue]\r\nspeed=300\r\n");
	App app(file);
	app.Resize(960, 500);
	const HWND hwnd = app.window.Window();
	app.window.Current().Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(100, { 30 }).c_str()));
	OtherApp other;
	const auto press = [&](std::initializer_list<WORD> keys) {
		std::vector<INPUT> inputs;
		for (const DWORD up : { 0ul, static_cast<DWORD>(KEYEVENTF_KEYUP) }) {
			for (const WORD each : keys) {
				INPUT &input = inputs.emplace_back();
				input.type = INPUT_KEYBOARD;
				input.ki.wVk = each;
				input.ki.dwFlags = up;
			}
		}
		SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
		app.Wait(200);
	};
	const auto start = [&] { press({ VK_CONTROL, VK_MENU, 'S' }); };

	if (!other.Enter(app)) {
		return;
	}
	start();
	CHECK_FALSE(app.Playing());		// 最前面でなければ、効かない
	SetForegroundWindow(hwnd);
	app.Pin();
	REQUIRE(other.Enter(app));
	start();
	CHECK(app.Playing());
	start();
	CHECK_FALSE(app.Playing());
	press({ VK_F24 });
	press({ VK_F24 });
	press({ VK_CONTROL, VK_MENU, 'A' });		// 読めない割り当ては、元のまま
	press({ VK_CONTROL, VK_MENU, 'X' });
	CHECK(app.Top() == 30);
	press({ VK_CONTROL, VK_MENU, 'W' });
	CHECK(app.Top() == 0);
	app.window.Current().Send(SCI_SETFIRSTVISIBLELINE, 50);
	press({ VK_CONTROL, VK_MENU, 'Q' });
	CHECK(app.Top() == 0);
	for (const bool iconic : { true, false }) {
		press({ VK_CONTROL, VK_MENU, 'T' });
		CHECK((IsIconic(hwnd) != FALSE) == iconic);
		CHECK(other.InFront());
	}
	// パネルを、本物のマウスで押しても、使っているアプリが手前のままで、続けて打ったキーが届く
	const auto move = [&](int x, int y) {
		POINT at = { Scale(hwnd, x), Scale(hwnd, y) };
		ClientToScreen(hwnd, &at);
		SetCursorPos(at.x, at.y);
		app.Wait(50);
	};
	const auto button = [&](std::initializer_list<DWORD> flags) {
		std::vector<INPUT> inputs;
		for (const DWORD each : flags) {
			INPUT &input = inputs.emplace_back();
			input.type = INPUT_MOUSE;
			input.mi.dwFlags = each;
		}
		SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
		app.Wait(200);
	};
	const auto click = [&](int x, int y) {
		move(x, y);
		button({ MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP });		// 続けて送る。タイトルバーは、押している間、戻ってこない
	};
	const auto reaches = [&] {
		const int before = other.keys;
		press({ 'A' });
		return other.InFront() && other.keys == before + 1;
	};
	REQUIRE(other.Enter(app));
	CHECK(reaches());
	for (const bool playing : { true, false }) {
		click(156, 20);
		CHECK(app.Playing() == playing);
		CHECK(reaches());
	}
	// 文字の大きさのつまみは、窓の外まで動かしても、ついてくる
	move(490, 20);
	button({ MOUSEEVENTF_LEFTDOWN });
	move(-200, 300);
	button({ MOUSEEVENTF_LEFTUP });
	CHECK(reaches());
	const std::string text = app.Text();
	for (const int y : { 200, -15 }) {		// 本文かタイトルバーを押したら、打てるように手前に出る
		REQUIRE(other.Enter(app));
		click(600, y);
		CHECK(GetForegroundWindow() == hwnd);
		CHECK(GetFocus() == app.window.Current().Window());
	}
	press({ 'A' });
	CHECK(app.Text() != text);

	// 最大化していたら、最大化したまま戻す
	ShowWindow(hwnd, SW_MAXIMIZE);
	REQUIRE(other.Enter(app));
	for (const bool iconic : { true, false }) {
		SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::Minimize), 0);
		CHECK((IsIconic(hwnd) != FALSE) == iconic);
		CHECK((IsZoomed(hwnd) != FALSE) == !iconic);
	}
	app.Wait(50);
	CHECK(other.InFront());
	ShowWindow(hwnd, SW_RESTORE);
	SetForegroundWindow(hwnd);
	app.Pin();
	REQUIRE(other.Enter(app));
	start();
	CHECK_FALSE(app.Playing());
	SendMessageW(hwnd, WM_CLOSE, 0, 0);
	if (app.window.Window()) {
		app.Answer(1);
	}
	const std::string bytes = ReadBytes(file);
	CHECK(bytes.find("[key]\r\nfaster=F24\r\nslower=S\r\nstart_stop=Ctrl+Alt+S\r\n") == 0);
	CHECK(bytes.find("speed=320\r\n") != std::string::npos);
	CHECK(bytes.find("size=" + std::to_string(sizeSlider.minimum) + "\r\n") != std::string::npos);
}

TEST_CASE("キー操作の一覧に、ほかのアプリが使っているキーを示す") {
	App app;
	REQUIRE(RegisterHotKey(nullptr, 1, MOD_CONTROL | MOD_ALT, 'D'));
	for (const bool pinned : { false, true }) {
		if (pinned) {
			app.Pin();
		}
		app.Run(Command::Keys);
		REQUIRE(app.Asking());
		const std::string text = Utf8(app.Owner<Sheet>(sheetPart).Text());
		CHECK(text.find("Ctrl+Alt+S\t文字送りの開始・停止\n") != std::string::npos);
		CHECK(text.find("Ctrl+Alt+D\t速く（ほかのアプリが使用中）\n") != std::string::npos);
		app.Key(VK_ESCAPE);
		CHECK_FALSE(app.Asking());
	}
	UnregisterHotKey(nullptr, 1);
}

TEST_CASE("見出しを太字にする") {
	App app;
	app.Resize(420, 300);
	const auto bold = [&](int line) {
		const Document &document = app.window.Current();
		UpdateWindow(document.Window());
		const LRESULT style = document.Send(SCI_GETSTYLEAT, static_cast<WPARAM>(document.Send(SCI_POSITIONFROMLINE, static_cast<WPARAM>(line))));
		return document.Send(SCI_STYLEGETWEIGHT, static_cast<WPARAM>(style)) == SC_WEIGHT_BOLD;
	};
	app.window.Current().Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("# 一\n本文\n###### 六\n####### 七\n#x\n#\u3000全角\n# 終わり"));
	const std::vector<bool> expected = { true, false, true, false, false, true, true };
	for (size_t i = 0; i < expected.size(); i++) {
		CAPTURE(i);
		CHECK(bold(static_cast<int>(i)) == expected[i]);
	}
	app.window.Current().Send(SCI_GOTOPOS, 0);
	app.Type(L"x");
	CHECK_FALSE(bold(0));
	CHECK(bold(2));
	app.Run(Command::Undo);
	CHECK(bold(0));

	// 設定ファイルやプログラムの注釈は、太字にしない。名前を変えたら、すぐに変わる
	const auto folder = NewFolder(L"heading");
	for (const wchar_t *const name : { L"a.py", L"a.md", L"a.TXT", L"a" }) {
		WriteBytes(folder / name, "# 一\n");
		app.window.Open({ (folder / name).wstring() });
		CHECK(bold(0) == (std::wstring(name).size() > 1 && std::wstring(name) != L"a.py"));
	}
	app.window.Open({ (folder / L"a.md").wstring() });
	CHECK(bold(0));
	const codec::Format format = app.window.Current().Format();
	CHECK_FALSE(app.window.Current().Save((folder / L"b.ini").wstring(), format).error);
	CHECK_FALSE(bold(0));
	CHECK_FALSE(app.window.Current().Save((folder / L"b.txt").wstring(), format).error);
	CHECK(bold(0));
}

TEST_CASE("空白と改行の記号を出す。行の折り返しは変わらない") {
	App app;
	app.Resize(300, 300);
	const Document &document = app.window.Current();
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("あ\u3000い う\tえ\u3000\u3000お か\tき\u3000\u3000\u3000\u3000\u3000\u3000く\r\nけ\n"));
	const LRESULT rows = document.Send(SCI_WRAPCOUNT, 0);
	const LRESULT end = document.Send(SCI_POINTXFROMPOSITION, 0, document.Send(SCI_GETLINEENDPOSITION, 0));
	const auto symbol = [&](const char *text) {
		char found[16] = {};
		document.Send(SCI_GETREPRESENTATION, reinterpret_cast<WPARAM>(text), reinterpret_cast<LPARAM>(found));
		return std::string(found);
	};
	CHECK(rows > 1);
	for (const bool on : { true, false }) {
		app.Run(Command::Symbols);
		CHECK((document.Send(SCI_GETVIEWWS) != SCWS_INVISIBLE) == on);
		CHECK((document.Send(SCI_GETVIEWEOL) != 0) == on);
		CHECK(symbol("\u3000") == (on ? "□" : ""));
		CHECK(document.Send(SCI_WRAPCOUNT, 0) == rows);
		CHECK(document.Send(SCI_POINTXFROMPOSITION, 0, document.Send(SCI_GETLINEENDPOSITION, 0)) == end);
	}

	// とても長い行は、幅の計算のしかたが変わる
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>((std::string(20000, 'a') + "\n").c_str()));
	for (int i = 0; i < 2; i++) {
		app.Run(Command::Symbols);
		CHECK(document.Send(SCI_WRAPCOUNT, 0) > 100);
	}
}

TEST_CASE("行を、切り取る、消す、複製する") {
	App app;
	app.Type(L"一\n二\n三\n四");
	const auto at = [&](int line) { app.window.Current().Send(SCI_GOTOLINE, static_cast<WPARAM>(line)); };
	at(1);
	app.Key('E', true);
	CHECK(app.Text() == "一\r\n三\r\n四");
	at(2);
	app.Run(Command::Paste);
	CHECK(app.Text() == "一\r\n三\r\n二\r\n四");
	at(0);
	app.Key('E', true, true);
	CHECK(app.Text() == "三\r\n二\r\n四");
	at(1);
	app.Key('I', true);
	CHECK(app.Text() == "三\r\n二\r\n二\r\n四");
	for (int i = 0; i < 4; i++) {
		app.Run(Command::Undo);
	}
	CHECK(app.Text() == "一\r\n二\r\n三\r\n四");
}

TEST_CASE("設定を覚える。最前面は覚えない") {
	const auto file = NewFolder(L"settings") / L"設定.ini";
	WriteBytes(file, "; 注釈\r\n[view]\r\nunknown=1\r\n[edit]\r\nsize=120\r\n");
	const RECT edit = ScreenArea(60, 70, 700, 400);
	const RECT cue = ScreenArea(200, 30, 500, 400);
	{
		App app(file);
		CHECK(app.TextSize() == 120);
		app.Run(Command::Wrap);
		app.Move(edit);
		app.Pin();
		app.Move(cue);
		app.Wheel(MK_CONTROL, 1);
		app.Wheel(MK_CONTROL | MK_SHIFT, 2);
	}
	const std::string bytes = ReadBytes(file);
	CHECK(bytes.find(std::string("; 注釈\r\n[view]\r\nunknown=1\r\nwrap=0\r\n[edit]\r\nsize=120\r\nwindow=") + std::to_string(edit.left) + "," + std::to_string(edit.top) + ",") == 0);
	CHECK(bytes.find("font=") == bytes.npos);		// 変えていないものは、書かない
	App app(file);
	const HWND hwnd = app.window.Window();
	CHECK_FALSE(Topmost(hwnd));
	CHECK(Same(Outer(hwnd), edit));
	CHECK(app.TextSize() == 120);
	CHECK(app.Opacity() == 255);
	CHECK(app.window.Current().Send(SCI_GETWRAPMODE) == SC_WRAP_NONE);
	app.Pin();
	CHECK(Same(Outer(hwnd), cue));
	CHECK(app.TextSize() == 130);
	CHECK(app.Opacity() == 230);
}

TEST_CASE("設定が壊れていても、起動する。画面の外なら、中へ戻す") {
	const auto file = NewFolder(L"broken-settings") / L"a.ini";
	const std::string broken = "\xFF\xFE[view\nwrap=2\n[view]\nwrap=yes\nfont=ないフォント\n[edit]\nsize=9999\nwindow=99999,-99999,600,400\n[cue]\nsize=\nspeed=abc\ntransparency=-5\nwindow=1,2,3";
	WriteBytes(file, broken);
	App app(file);
	CHECK(app.TextSize() == 100);
	CHECK(app.window.Current().Send(SCI_GETWRAPMODE) == SC_WRAP_CHAR);
	const RECT area = Outer(app.window.Window());
	RECT work = {};
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	CHECK(area.right <= work.right + Scale(app.window.Window(), 16));
	CHECK(area.top >= work.top);
	RECT client = {};
	GetClientRect(app.window.Window(), &client);
	CHECK(client.right == Scale(app.window.Window(), 600));
	app.Pin();
	CHECK(app.Opacity() == 255);
	CHECK(Same(Outer(app.window.Window()), area));
	CHECK(FindFont("ないフォント") == FindFont({}));
}

TEST_CASE("2つの窓が、別の設定を変えても、どちらも残る") {
	const auto file = (NewFolder(L"two-settings") / L"a.ini").wstring();
	const Settings start = Settings::Load(file);
	Settings first = start;
	Settings second = start;
	first.wrap = false;
	first.font = "游ゴシック Medium";
	second.speed = 420;
	second.wrap = true;
	CHECK(first.Save(file, start));
	CHECK(second.Save(file, start));
	Settings now = Settings::Load(file);
	CHECK_FALSE(now.wrap);
	CHECK(now.font == "游ゴシック Medium");
	CHECK(now.speed == 420);
	CHECK_FALSE(now.edit.window);

	// 読めない間は、書かない。空とみなして、ほかの設定を失わないように
	first.edit.transparency = 30;
	const HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK_FALSE(first.Save(file, start));
	CloseHandle(held);
	CHECK(first.Save(file, start));
	now = Settings::Load(file);
	CHECK(now.edit.transparency == 30);
	CHECK(now.cue.transparency == 0);
	CHECK(now.speed == 420);

	// ほかの窓が読み書きしている間は、待つ
	const HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Chamemoleon.Settings");
	first.speed = 200;
	std::thread writing([&] { first.Save(file, start); });
	Sleep(300);
	CHECK(ReadBytes(file).find("speed=420") != std::string::npos);
	ReleaseMutex(mutex);
	writing.join();
	CloseHandle(mutex);
	CHECK(Settings::Load(file).speed == 200);
}

TEST_CASE("最近使ったファイルを覚え、メニューから開く。一覧は消せる") {
	const auto folder = NewFolder(L"recent");
	const auto file = (folder / L"a.ini").wstring();
	const std::vector<std::wstring> paths = NewFiles(folder, 3);
	App app(file);
	CHECK_FALSE(Find(app.Menu([&] { app.Key(VK_F10); }), L"最近使ったファイル").enabled);
	app.window.Open({ paths[0], paths[1], (folder / L"まだない.txt").wstring() });
	CHECK(Settings::Recent(file) == std::vector<std::wstring>{ paths[1], paths[0] });
	app.window.Open({ paths[0] });		// もう開いているものへ移るだけ
	app.Run(Command::New);
	app.window.Open({ paths[2] });
	CHECK(Settings::Recent(file) == std::vector<std::wstring>{ paths[2], paths[1], paths[0] });
	const auto items = app.Menu([&] { app.Key(VK_F10); });
	CHECK(Find(items, L"最近使ったファイル").enabled);

	// 閉じてから、一覧で選ぶ。なくなったファイルは、空の新規にせず、知らせる
	for (size_t i = app.window.Count(); i > 0; i--) {
		app.Run(Command::CloseTab);
	}
	const auto recent = [](int index) { return static_cast<Command>(static_cast<int>(Command::Recent) + index); };
	app.Run(recent(1));
	CHECK(app.window.Current().Path() == paths[1]);
	CHECK(Settings::Recent(file)[0] == paths[1]);
	std::filesystem::remove(paths[0]);
	app.Run(recent(2));
	CHECK(app.window.Current().Path() == paths[1]);
	CHECK(app.Told().find("を開けませんでした。") != std::string::npos);
	app.Run(recent(99));
	CHECK(app.window.Count() == 1);

	// 多ければ、古いものから外す。ほかの設定は変えない
	for (int i = 0; i < 12; i++) {
		Settings::AddRecent(file, L"C:\\資料\\" + std::to_wstring(i) + L".txt");
	}
	Settings::AddRecent(file, L"c:\\資料\\5.TXT");
	const std::vector<std::wstring> now = Settings::Recent(file);
	CHECK(now.size() == 10);
	CHECK(now[0] == L"c:\\資料\\5.TXT");
	CHECK(now[1] == L"C:\\資料\\11.txt");
	CHECK(now[9] == L"C:\\資料\\2.txt");
	app.Run(Command::ClearRecent);
	CHECK(Settings::Recent(file).empty());
}

TEST_CASE("ほかの窓に、ファイルを開かせる。最前面にしている窓には渡さない") {
	const auto paths = NewFiles(NewFolder(L"hand-over"), 2);
	CHECK_FALSE(MainWindow::HandOver(paths));		// 渡せる窓がない
	App app;
	const HWND hwnd = app.window.Window();
	if (!guard->Hidden()) {
		CHECK_FALSE(MainWindow::HandOver(paths));	// 相手から見える窓では、開かない
		return;
	}
	CHECK(MainWindow::HandOver(paths));
	CHECK(app.window.Count() == 2);
	CHECK(app.window.Current().Path() == paths[1]);
	app.Pin();
	CHECK_FALSE(MainWindow::HandOver({ paths[0] }));
	CHECK(app.window.Current().Path() == paths[1]);
	app.Pin();
	app.PressEye(1);
	CHECK_FALSE(MainWindow::HandOver({ paths[0] }));
	app.PressEye(0);
	app.Run(Command::New);

	// 2つあれば、手前のほうが受け取る。最前面の窓があれば、その下に隠れないように、画面の端に出る
	app.Pin();
	{
		App other(NewFolder(L"beside") / L"a.ini");
		RECT work = {};
		SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
		const RECT area = Outer(other.window.Window());
		CHECK((area.left == work.left || area.right == work.right));
	}
	app.Pin();
	{
		App second;
		CHECK(MainWindow::HandOver({ paths[0] }));
		CHECK(second.window.Current().Path() == paths[0]);
		CHECK(app.window.Current().Blank());
	}

	// 決まった形でないものは、受け取らない
	std::wstring text = paths[0];
	COPYDATASTRUCT data = { 1, static_cast<DWORD>(text.size() * sizeof(wchar_t)), text.data() };
	CHECK_FALSE(SendMessageW(hwnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data)));
	CHECK(app.window.Current().Blank());
}

TEST_CASE("新しい窓は、ほかの窓に重ならない所に出し、動かさなければ、覚えた場所を変えない") {
	const auto file = NewFolder(L"cascade") / L"a.ini";
	const RECT area = ScreenArea(60, 70, 500, 300);
	{
		App app(file);
		app.Move(area);
		SendMessageW(app.window.Window(), WM_CLOSE, 0, 0);
	}
	const std::string bytes = ReadBytes(file);
	App first(file);
	App second(file);
	App third(file);
	const int step = Scale(first.window.Window(), 24);
	CHECK(Same(Outer(first.window.Window()), area));
	CHECK(Outer(second.window.Window()).left == Outer(first.window.Window()).left + step);
	CHECK(Outer(third.window.Window()).top == Outer(first.window.Window()).top + step * 2);
	SendMessageW(first.window.Window(), WM_CLOSE, 0, 0);
	SendMessageW(third.window.Window(), WM_CLOSE, 0, 0);
	SendMessageW(second.window.Window(), WM_CLOSE, 0, 0);
	CHECK(ReadBytes(file) == bytes);
}

TEST_CASE("ほかのソフトが変えたファイルを、手前に来たときに読み直す") {
	const auto folder = NewFolder(L"changed");
	const auto path = folder / L"a.txt";
	WriteBytes(path, Script(100, {}));
	App app;
	app.Resize(420, 300);
	const HWND hwnd = app.window.Window();
	app.window.Open({ path.wstring() });
	app.window.Current().GoToLine(52);
	app.window.Current().Send(SCI_SETFIRSTVISIBLELINE, 50);
	// ほかのアプリから戻ってきたとき
	const auto come = [&] {
		SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
		app.Wait(100);
	};
	const auto answer = [&](size_t button) {
		app.Click(app.Part(noticePart), app.NoticeAt(noticePart, L"ほかのソフトで変更されました", { L"読み直す", L"このまま" }, button));
	};
	come();
	CHECK(app.Told().empty());

	// 書き換えていなければ、そのまま読み直す。読んでいた行は保つ
	WriteBytes(path, Script(120, {}));
	come();
	CHECK(app.Text() == Script(120, {}));
	CHECK(app.Told() == "ほかのソフトの変更を読み込みました");
	CHECK(app.Top() == 50);
	CHECK(app.window.Current().Line() == 52);
	CHECK_FALSE(app.window.Current().Modified());

	// 書き換えていれば、どうするかを尋ねる。答えるまでは、何度でも
	app.Type(L"x");
	const std::string mine = app.Text();
	WriteBytes(path, "短くした");
	for (int i = 0; i < 2; i++) {
		come();
		CHECK(app.Told() == "ほかのソフトで変更されました");
		CHECK(app.Text() == mine);
	}
	answer(1);			// このまま
	come();
	CHECK(app.Told().empty());
	CHECK(app.Text() == mine);
	WriteBytes(path, "もっと短く");
	come();
	answer(0);			// 読み直す
	CHECK(app.Text() == "もっと短く");
	CHECK_FALSE(app.window.Current().Modified());

	// 自分で保存したものは、知らせない。調べている間に保存しても、取り違えない
	app.Type(L"x");
	SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
	SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::Save), 0);
	app.Wait(200);
	CHECK(app.Told().empty());
	CHECK(app.window.Current().Send(SCI_CANUNDO));
	come();
	CHECK(app.Told().empty());

	// なくなったら、1回だけ知らせる。同じものが戻っただけなら、何もしない
	const auto away = folder / L"away.txt";
	app.Type(L"y");
	std::filesystem::rename(path, away);
	come();
	CHECK(app.Told() == "元のファイルがありません。保存すると作り直します");
	app.Run(Command::New);
	app.Run(Command::PreviousTab);
	app.Wait(100);
	CHECK(app.Told().empty());
	std::filesystem::rename(away, path);
	come();
	CHECK(app.Told().empty());
	std::filesystem::remove(path);
	app.Run(Command::Save);
	CHECK(ReadBytes(path) == app.Text());

	// 手前に来たときに気づいていなくても、保存で、ほかのソフトの変更を黙って消さない
	app.Type(L"z");
	WriteBytes(path, "ほかで直した");
	app.Run(Command::Save);
	CHECK(app.Told() == "ほかのソフトで変更されました");
	CHECK(ReadBytes(path) == "ほかで直した");
	CHECK(app.window.Current().Modified());
	answer(1);			// このまま保存する
	CHECK(ReadBytes(path) == app.Text());
	CHECK_FALSE(app.window.Current().Modified());

	// タブを替えたときにも調べる
	app.Run(Command::NextTab);
	app.Wait(100);
	WriteBytes(path, "戻ったら新しい");
	app.Run(Command::PreviousTab);
	app.Wait(100);
	CHECK(app.Text() == "戻ったら新しい");

	// 確認の面を出している間は、変えない
	app.Type(L"y");
	app.Run(Command::CloseTab);
	REQUIRE(app.Asking());
	WriteBytes(path, "面の後ろ");
	come();
	CHECK(app.Asking());
	CHECK(app.Told() != "ほかのソフトで変更されました");
	app.Key(VK_ESCAPE);
	come();
	CHECK(app.Told() == "ほかのソフトで変更されました");
}

TEST_CASE("読み直すとき、判別できなければ、前の文字コードで開く") {
	const auto path = NewFolder(L"reload") / L"a.txt";
	const auto wide = [](const std::wstring &text) { return std::string(reinterpret_cast<const char *>(text.data()), text.size() * sizeof(wchar_t)); };
	WriteBytes(path, wide(L"abc"));		// BOMのないUTF-16
	App app;
	app.window.Open({ path.wstring() });
	CHECK_FALSE(app.window.Current().Exact());
	app.Run(Command::ReopenUtf16);
	CHECK(app.Text() == "abc");
	const auto change = [&](const std::string &bytes) {
		WriteBytes(path, bytes);
		SendMessageW(app.window.Window(), WM_ACTIVATE, WA_ACTIVE, 0);
		app.Wait(100);
	};
	change(wide(L"defg"));
	CHECK(app.Text() == "defg");
	CHECK(app.window.Current().Exact());
	CHECK(app.window.Current().Format().encoding == Encoding::Utf16Le);
	change("\x82\xA0");					// Shift_JISの「あ」に変わった
	CHECK(app.Text() == "あ");
	CHECK(app.window.Current().Format().encoding == Encoding::ShiftJis);
	change("only ASCII");
	CHECK(app.window.Current().Format().encoding == Encoding::ShiftJis);
	change("あいう");
	CHECK(app.Text() == "あいう");
	CHECK(app.window.Current().Format().encoding == Encoding::Utf8);
}

TEST_CASE("変換の候補の一覧を、本体の中の、変換している所のそばに出す") {
	App app;
	const HWND hwnd = app.window.Window();
	const Document &document = app.window.Current();
	const HWND list = app.Part(candidatePart);
	Candidates *const candidates = Candidates::Of(document.Window());
	REQUIRE(candidates);
	CHECK(Candidates::Of(app.SearchField()) == candidates);
	CHECK_FALSE(IsWindowVisible(list));
	const std::vector<std::wstring> words = { L"記者の", L"貴社の", L"汽車の", L"帰社の", L"喜捨の", L"騎射の", L"きしゃの", L"キシャノ", L"とても長い候補がひとつだけ混じっていても窓の幅を超えない" };
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("一\r\n二\r\n三\r\n四\r\n五\r\n六\r\n七"));
	for (const SIZE &size : { SIZE{ 960, 500 }, SIZE{ 420, 300 }, SIZE{ 240, 200 } }) {
		app.Resize(size.cx, size.cy);
		for (const int line : { 0, 3, 6 }) {
			CAPTURE(size.cx);
			CAPTURE(line);
			document.Send(SCI_GOTOLINE, static_cast<WPARAM>(line));
			candidates->Show(document.Window(), { words, 8, 0, 9 });
			CHECK(IsWindowVisible(list));
			const RECT area = app.Area(list);
			RECT client = {};
			GetClientRect(hwnd, &client);
			CHECK(area.left >= 0);
			CHECK(area.top >= 0);
			CHECK(area.right <= client.right);
			CHECK(area.bottom <= client.bottom + 1);
			CHECK(area.bottom - area.top > Scale(hwnd, 30));
			// 変換している行には、重ならない
			POINT at = { 0, static_cast<LONG>(document.Send(SCI_POINTYFROMPOSITION, 0, document.Send(SCI_GETCURRENTPOS))) };
			MapWindowPoints(document.Window(), hwnd, &at, 1);
			CHECK((area.top >= at.y + document.Send(SCI_TEXTHEIGHT) || area.bottom <= at.y));
		}
	}
	SendMessageW(document.Window(), WM_KILLFOCUS, 0, 0);
	CHECK_FALSE(IsWindowVisible(list));
	candidates->Show(document.Window(), { words, 0, 0, 9 });
	SendMessageW(document.Window(), WM_IME_NOTIFY, IMN_CLOSECANDIDATE, 1);
	CHECK_FALSE(IsWindowVisible(list));

	// 標準の一覧は出させない。ただし、中身を読めない日本語入力なら、標準のものに任せて知らせる
	const auto allowed = [&] {
		LPARAM flags = ISC_SHOWUIALL;
		CHECK_FALSE(candidates->Take(document.Window(), WM_IME_SETCONTEXT, TRUE, flags));
		return (flags & ISC_SHOWUIALLCANDIDATEWINDOW) != 0;
	};
	CHECK_FALSE(allowed());
	const auto finish = [&] {
		SendMessageW(document.Window(), WM_IME_NOTIFY, IMN_OPENCANDIDATE, 1);
		CHECK_FALSE(IsWindowVisible(list));
		CHECK_FALSE(allowed());
		SendMessageW(document.Window(), WM_IME_ENDCOMPOSITION, 0, 0);
	};
	finish();		// 打っている間は、中身がなくても困らない
	CHECK_FALSE(allowed());
	document.Send(SCI_SETINDICATORCURRENT, INDICATOR_IME + 1);		// 変換している文節
	document.Send(SCI_INDICATORFILLRANGE, 0, 3);
	document.Send(SCI_GOTOPOS, 3);
	finish();
	CHECK(allowed());
	CHECK(app.Told() == "この日本語入力では、変換の候補が相手に映ります");
}

TEST_CASE("相手から見える間は、「映らないか確かめる」で、映っていると出る") {
	App app;
	app.Pin();		// ほかの窓の下に隠れないように
	app.PressEye(1);
	SetLayeredWindowAttributes(app.window.Window(), 0, 100, LWA_ALPHA);
	app.Run(Command::Look);
	CHECK(app.Told() == "映っています");
	CHECK(app.Opacity() == 100);
}

TEST_CASE("テーマを選ぶと、本文と入力欄の色も変わり、次に開いたときも同じ") {
	const auto file = NewFolder(L"theme") / L"a.ini";
	{
		App app(file);
		CHECK(dark == false);		// 選ばなければ、Windowsの設定。検査の環境では、明るい
		app.Run(Command::ThemeDark);
		CHECK(dark);
		SendMessageW(app.window.Window(), WM_SETTINGCHANGE, 0, 0);		// Windowsの設定には、もう合わせない
		CHECK(dark);
	}
	CHECK(ReadBytes(file).find("theme=dark\r\n") != std::string::npos);
	App app(file);
	CHECK(dark);
	app.Resize(960, 500);
	app.Run(Command::ThemeWindows);
	CHECK_FALSE(dark);
	app.Run(Command::Find);
	app.window.Current().Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(Script(100, {}).c_str()));
	app.window.Current().Send(SCI_SETFIRSTVISIBLELINE, 50);
	for (const bool black : { true, false }) {
		app.Run(black ? Command::ThemeDark : Command::ThemeLight);
		const Colors wanted = black ? darkColors : Colors();
		CHECK(colors.panel == wanted.panel);
		for (const HWND editor : { app.window.Current().Window(), app.SearchField() }) {
			const auto send = [&](UINT message, WPARAM wParam) { return static_cast<COLORREF>(SendMessageW(editor, message, wParam, 0)); };
			CHECK(send(SCI_STYLEGETBACK, STYLE_DEFAULT) == Bgr(wanted.body));
			CHECK(send(SCI_STYLEGETFORE, STYLE_DEFAULT) == Bgr(wanted.text));
			CHECK(send(SCI_GETCARETFORE, 0) == Bgr(wanted.text));
			CHECK((send(SCI_GETELEMENTCOLOUR, SC_ELEMENT_SELECTION_BACK) & 0xFFFFFF) == Bgr(wanted.selection));
		}
		CHECK(static_cast<COLORREF>(app.window.Current().Send(SCI_INDICGETFORE, Document::matchIndicator)) == Bgr(wanted.match));
		CHECK(app.Top() == 50);
	}
}

TEST_CASE("太さを含むフォントの名前を、系列の名前と太さに分ける") {
	const BodyFont font = FindFont("Segoe UI Semibold");
	if (font == FindFont({})) {
		MESSAGE("このフォントがないので、調べられない");
		return;
	}
	CHECK(font.family == "Segoe UI");
	CHECK(font.weight == 600);
}

TEST_CASE("フォントを選ぶ") {
	const auto file = NewFolder(L"font") / L"a.ini";
	App app(file);
	SetTimer(nullptr, 0, 50, [](HWND, UINT, UINT_PTR id, DWORD) {
		if (const HWND window = FindShown(L"#32770")) {
			KillTimer(nullptr, id);
			// 変換の候補の一覧を、この画面の中の、いちばん手前に出す
			HWND field = nullptr;
			EnumChildWindows(window, [](HWND child, LPARAM found) -> BOOL {
				wchar_t name[8] = L"";
				GetClassNameW(child, name, 8);
				return std::wstring_view(name) != L"Edit" || (*reinterpret_cast<HWND *>(found) = child, FALSE);
			}, reinterpret_cast<LPARAM>(&field));
			SetFocus(field);
			Candidates *const candidates = Candidates::Of(field);
			CHECK(candidates);
			if (candidates) {
				candidates->Show(field, { { L"記者の", L"貴社の" }, 0, 0, 2 });
				RECT area = {};
				GetWindowRect(candidates->Window(), &area);
				CHECK(IsWindowVisible(candidates->Window()));
				CHECK(WindowFromPoint({ (area.left + area.right) / 2, (area.top + area.bottom) / 2 }) == candidates->Window());
				SendMessageW(field, WM_IME_NOTIFY, IMN_CLOSECANDIDATE, 1);
				CHECK_FALSE(IsWindowVisible(candidates->Window()));
				candidates->onGiveUp();
			}
			PostMessageW(window, WM_COMMAND, IDOK, 0);
		}
	});
	app.Run(Command::Font);
	CHECK(app.Told() == "この日本語入力では、変換の候補が相手に映ります");
	CHECK(app.TextSize() == 100);		// 大きさを変えずに決めた
	SendMessageW(app.window.Window(), WM_CLOSE, 0, 0);
	CHECK(ReadBytes(file).find("[view]\r\nfont=") == 0);
}

TEST_CASE("メニューの項目") {
	const auto path = NewFolder(L"menu") / L"a.txt";
	WriteBytes(path, "a");
	App app;
	std::vector<MenuItem> items = app.Menu([&] { app.Key(VK_F10); });
	std::vector<std::wstring> texts;
	for (const MenuItem &each : items) {
		texts.push_back(each.text);
	}
	CHECK(texts == std::vector<std::wstring>{ L"新規\tCtrl+N", L"開く…\tCtrl+O", L"最近使ったファイル", L"保存\tCtrl+S", L"名前を付けて保存…\tCtrl+Shift+S",
		L"文字コードを選んで開き直す", L"", L"検索\tCtrl+F", L"置換\tCtrl+R", L"行へ移動…\tCtrl+J", L"", L"折り返し", L"行番号", L"ステータスバー", L"空白と改行の記号", L"フォント…", L"テーマ",
		L"", L"新しいウィンドウ\tCtrl+Shift+N", L"映らないか確かめる", L"キー操作の一覧", L"Chamemoleonについて", L"終了" });
	CHECK(Find(items, L"折り返し").checked);
	CHECK(Find(items, L"行番号").checked);
	CHECK(Find(items, L"ステータスバー").checked);
	CHECK_FALSE(Find(items, L"文字コードを選んで開き直す").enabled);

	app.window.Open({ path.wstring() });
	app.Run(Command::Wrap);
	items = app.Menu([&] { app.Key(VK_F10); });
	CHECK_FALSE(Find(items, L"折り返し").checked);
	CHECK(Find(items, L"文字コードを選んで開き直す").enabled);

	const auto rightClick = [&] {
		SendMessageW(app.window.Current().Window(), WM_CONTEXTMENU, reinterpret_cast<WPARAM>(app.window.Current().Window()), -1);
	};
	items = app.Menu(rightClick);
	REQUIRE(items.size() == 5);
	CHECK_FALSE(Find(items, L"元に戻す").enabled);
	CHECK_FALSE(Find(items, L"切り取り").enabled);
	CHECK_FALSE(Find(items, L"コピー").enabled);
	CHECK(Find(items, L"すべて選択").enabled);
	app.Type(L"b");
	app.Run(Command::SelectAll);
	items = app.Menu(rightClick);
	CHECK(Find(items, L"元に戻す").enabled);
	CHECK(Find(items, L"切り取り").enabled);
	app.Run(Command::Copy);
	CHECK(Find(app.Menu(rightClick), L"貼り付け").enabled);
	app.Run(Command::Cut);
	CHECK(app.Text().empty());
	app.Run(Command::Paste);
	CHECK(app.Text() == "ba");
	app.Run(Command::Undo);
	CHECK(app.Text().empty());
}

TEST_CASE("タブをマウスで操作する") {
	const auto paths = NewFiles(NewFolder(L"mouse"), 3);
	App app;
	app.window.Open(paths);
	const auto at = [&](int tab) { return MAKELPARAM(Scale(app.window.Window(), 6 + 200 * tab + 20), Scale(app.window.Window(), 10)); };
	SendMessageW(app.Part(tabPart), WM_LBUTTONDOWN, MK_LBUTTON, at(0));
	SendMessageW(app.Part(tabPart), WM_LBUTTONUP, 0, at(0));
	CHECK(app.Text() == "file 1");
	app.Type(L"x");

	// 中クリックでも、未保存なら確かめる
	const auto middle = [&](int tab) {
		SendMessageW(app.Part(tabPart), WM_MBUTTONDOWN, MK_MBUTTON, at(tab));
		SendMessageW(app.Part(tabPart), WM_MBUTTONUP, 0, at(tab));
	};
	middle(1);
	CHECK(app.window.Count() == 2);
	CHECK(app.Text() == "xfile 1");
	middle(0);
	CHECK(app.window.Count() == 2);
	app.Answer(1);
	CHECK(app.window.Count() == 1);
	CHECK(app.Text() == "file 3");
	CHECK(ReadBytes(paths[0]) == "file 1");
	app.Key('W', true);
	CHECK(app.window.Count() == 1);
	CHECK(app.window.Current().Blank());
}

TEST_CASE("文字コードを選んで開き直す") {
	const auto path = NewFolder(L"reopen") / L"a.txt";
	WriteBytes(path, "\x82\xA0\xFF\xFE\x81");		// どの文字コードとしても正しくない
	App app;
	app.window.Open({ path.wstring() });
	CHECK_FALSE(app.window.Current().Exact());
	CHECK(app.Telling());

	// 読み取り専用。保存しようとすると、もう一度知らせる
	app.Type(L"x");
	CHECK_FALSE(app.window.Current().Modified());
	const auto menu = app.Menu([&] { app.PressNotice(readOnly, { L"文字コードを選ぶ" }, 0); });
	REQUIRE(menu.size() == 3);
	CHECK(menu[0].text == L"UTF-8");
	CHECK(menu[1].text == L"UTF-16");
	CHECK(menu[2].text == L"Shift_JIS");
	CHECK_FALSE(app.Telling());
	for (const bool shift : { false, true }) {
		app.Key('S', true, shift);
		CHECK(app.Telling());
		CHECK(dialog.shown == 0);
		app.Run(Command::New);
		CHECK_FALSE(app.Telling());
		app.Run(Command::CloseTab);
	}
	CHECK(ReadBytes(path) == "\x82\xA0\xFF\xFE\x81");

	WriteBytes(path, "\x83\x65\x83\x58\x83\x67");
	app.Run(Command::ReopenShiftJis);
	CHECK(app.window.Current().Exact());
	CHECK(app.Text() == "\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88");
	CHECK_FALSE(app.Telling());

	// 未保存の変更があれば、確かめる。Enterでは決まらない
	app.Type(L"x");
	app.Run(Command::ReopenUtf16);
	REQUIRE(app.Asking());
	app.Key(VK_RETURN);
	CHECK(app.Asking());
	app.Key(VK_SPACE);
	CHECK_FALSE(app.Asking());
	CHECK(app.window.Current().Modified());
	app.Run(Command::ReopenUtf16);
	app.Answer(1);
	CHECK_FALSE(app.window.Current().Modified());
	CHECK(app.window.Current().Format().encoding == Encoding::Utf16Le);
}

TEST_CASE("表せない文字があれば、保存せずに知らせる") {
	const auto path = NewFolder(L"missing") / L"a.txt";
	WriteBytes(path, "\x83\x65\x0D\x0A");
	App app;
	app.window.Open({ path.wstring() });
	REQUIRE(app.window.Current().Format().encoding == Encoding::ShiftJis);
	app.window.Current().GoToLine(2);
	app.Type(L"a😀é");
	const std::string bytes = ReadBytes(path);
	app.Key('S', true);
	CHECK(ReadBytes(path) == bytes);
	CHECK(app.window.Current().Modified());
	const wchar_t *const text = L"Shift_JISで表せない文字が2か所あります";
	const std::vector<std::wstring> buttons = { L"最初の場所へ", L"UTF-8で保存" };

	// 知らせが出ている間に書き換えても、正しい場所へ移る
	app.window.Current().GoToLine(1);
	app.Type(L"あ");
	app.PressNotice(text, buttons, 0);
	std::string selected(16, '\0');
	selected.resize(static_cast<size_t>(app.window.Current().Send(SCI_GETSELTEXT, 0, reinterpret_cast<LPARAM>(selected.data()))));
	CHECK(selected == "\xF0\x9F\x98\x80");

	app.Key('S', true);
	app.PressNotice(text, buttons, 1);
	CHECK(app.window.Current().Format() == Format{ Encoding::Utf8, false, Eol::CrLf });
	CHECK_FALSE(app.window.Current().Modified());
	CHECK(ReadBytes(path) == app.Text());
	CHECK_FALSE(app.Telling());
}

TEST_CASE("ほかのタブで開いているファイルには、保存しない") {
	const auto paths = NewFiles(NewFolder(L"twice"), 2);
	App app;
	app.window.Open(paths);
	dialog.paths = { paths[0] };
	app.Key('S', true, true);
	CHECK(app.Telling());
	CHECK(ReadBytes(paths[0]) == "file 1");
	CHECK(app.window.Current().Path() == paths[1]);
}

TEST_CASE("ファイルを選ぶ画面を出している間は、閉じない") {
	const auto path = NewFolder(L"modal") / L"a.txt";
	App app;
	const HWND hwnd = app.window.Window();
	app.Type(L"x");
	dialog.paths = { path.wstring() };
	dialog.whileOpen = [&] {
		SendMessageW(hwnd, WM_CLOSE, 0, 0);
		SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::CloseTab), 0);
		CHECK(SendMessageW(hwnd, WM_QUERYENDSESSION, 0, 0) == FALSE);
		SendMessageW(hwnd, WM_DROPFILES, Dropped({ path.wstring() }), 0);
		CHECK(app.window.Count() == 1);
		CHECK_FALSE(app.Asking());
	};
	app.Key('S', true);
	CHECK(app.window.Window() == hwnd);
	CHECK(ReadBytes(path) == "x");
}

TEST_CASE("隠せない環境では、本文の代わりに知らせる。選べば、相手から見える状態で開く") {
	const Unsupported remote(CaptureGuard::Support::RemoteSession);
	App app;		// 知らせのボタンを押して始まる
	const HWND hwnd = app.window.Window();
	const auto opened = [&] { return IsWindowVisible(app.window.Current().Window()) && CaptureGuard::Actual(hwnd) == false; };
	CHECK(opened());
	CHECK_FALSE(app.Covered());
	for (const int width : { 420, 960 }) {
		app.Resize(width, 300);
		app.Pump();
		const RECT body = app.Area(app.window.Current().Window());
		const HDC dc = GetDC(hwnd);
		for (const LONG y : { body.top - 2, body.bottom - 2 }) {
			CHECK(GetPixel(dc, 1, y) == Bgr(colors.visible));
			CHECK(GetPixel(dc, body.right + 1, y) == Bgr(colors.visible));
		}
		CHECK(GetPixel(dc, Scale(hwnd, 200), body.bottom + 1) == Bgr(colors.visible));
		CHECK(GetPixel(dc, Scale(hwnd, width == 960 ? 418 : 200), body.top - 2) == Bgr(colors.body));		// 狭かったときの枠が残らない
		ReleaseDC(hwnd, dc);
	}
	app.Type(L"原稿");
	app.PressEye(0);
	CHECK_FALSE(opened());

	app.PressCurtain(0);
	app.Answer(0);
	CHECK(dialog.shown == 0);		// ファイルを選ぶ画面には、フォルダーの中の名前が並ぶ
	CHECK(app.Told() == "相手から見えないようにできないため、名前を付けて保存できません");
	CHECK(app.window.Window() == hwnd);
	CHECK_FALSE(opened());
	SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);		// 後ろにあった窓の、ボタンをいきなり押した
	const LPARAM open = app.CurtainAt(1);
	SendMessageW(app.Part(curtainPart), WM_LBUTTONDOWN, MK_LBUTTON, open);
	app.Pump();
	SendMessageW(app.Part(curtainPart), WM_LBUTTONUP, 0, open);
	CHECK(opened());
	CHECK(app.Text() == "原稿");
}

TEST_CASE("隠せなくなったとき、本文やファイル名を外し終えるまでは、隠しておく") {
	App app;
	if (!guard->Hidden()) {
		MESSAGE("この環境では隠せないので、調べられない");
		return;
	}
	const HWND hwnd = app.window.Window();
	const auto body = [&] { return IsWindowVisible(app.window.Current().Window()) != FALSE; };
	SUBCASE("ファイルを選ぶ画面は、隠したまま閉じる") {
		bool closed = false;
		dialog.whileOpen = [&] {
			const HWND names = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 50, 50, hwnd, nullptr, nullptr, nullptr);
			ShowWindow(names, SW_SHOW);
			const Unsupported remote(CaptureGuard::Support::RemoteSession);
			SendMessageW(hwnd, WM_DISPLAYCHANGE, 32, MAKELPARAM(1024, 768));
			for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); DispatchMessageW(&message)) {
				closed = closed || (message.hwnd == names && message.message == WM_COMMAND && LOWORD(message.wParam) == IDCANCEL);
			}
			CHECK(app.Covered());
			CHECK(CaptureGuard::Actual(hwnd) == false);
			CHECK(CaptureGuard::Actual(names) == true);
			DestroyWindow(names);
		};
		app.Key('O', true);
		CHECK(closed);
	}
	SUBCASE("最小化している間なら、戻したときに外す") {
		ShowWindow(hwnd, SW_MINIMIZE);
		const Unsupported remote(CaptureGuard::Support::RemoteSession);
		app.ChangeDisplay();
		CHECK(CaptureGuard::Actual(hwnd) == true);
		ShowWindow(hwnd, SW_RESTORE);
		app.Pump();
		CHECK(app.Covered());
		CHECK_FALSE(body());
		CHECK(CaptureGuard::Actual(hwnd) == false);
	}
	app.ChangeDisplay();		// また隠せるようになった
	CHECK_FALSE(app.Covered());
	CHECK(body());
	CHECK(CaptureGuard::Actual(hwnd) == true);
}

TEST_CASE("目で、相手から見えるかを切り替える") {
	App app;
	if (!guard->Hidden()) {
		MESSAGE("この環境では隠せないので、調べられない");
		return;
	}
	const HWND hwnd = app.window.Window();
	for (const bool pinned : { false, true }) {
		if (pinned) {
			app.Pin();
		}
		for (const int eye : { 0, 1, 1, 0 }) {		// 塗ってあるほうを押しても、何も起こらない
			app.PressEye(eye);
			CHECK_FALSE(app.Asking());
			CHECK(guard->Hidden() == (eye == 0));
			CHECK(CaptureGuard::Actual(hwnd) == (eye == 0));
			CHECK(app.EyeTip(0) == (eye == 0 ? "相手から見えていません" : "相手から見えないようにする"));
			CHECK(app.EyeTip(1) == (eye == 0 ? "相手から見えるようにする" : "相手から見えています"));
		}
	}
}

TEST_CASE("隠せなくなったら、本文とファイル名を外し、中身は残す") {
	const auto paths = NewFiles(NewFolder(L"cover"), 2);
	App app;
	app.window.Open(paths);
	app.Type(L"x");
	app.Key('R', true);
	app.PressRegex();
	app.Type(L"(file");
	REQUIRE(app.WaitFor([&] { return app.Telling(); }));
	app.Type(L"[");		// 次の理由が出る前に、隠せなくなる
	const HWND hwnd = app.window.Window();
	const auto visible = [](HWND window) { return IsWindowVisible(window) != FALSE; };
	SendMessageW(hwnd, WM_CLOSE, 0, 0);
	const LONG withName = app.Height(sheetPart);
	{
		const Unsupported old(CaptureGuard::Support::OldWindows);
		guard->SetHidden(true);
		app.Pump();
	}
	CHECK(visible(hwnd));
	CHECK_FALSE(app.Asking());
	CHECK_FALSE(app.Telling());
	CHECK(app.Covered());
	CHECK_FALSE(visible(app.window.Current().Window()));
	CHECK_FALSE(visible(app.Part(tabPart)));
	CHECK_FALSE(visible(app.Part(statusPart)));
	CHECK_FALSE(visible(app.SearchField()));
	CHECK(app.Area(app.Part(curtainPart)).top == 0);
	CHECK(GetFocus() == hwnd);
	CHECK(ImmGetContext(hwnd) == nullptr);		// 続けて打った日本語が、変換用の別の窓に出ない
	app.Resize(420, 400);
	app.Key(VK_TAB, true);
	app.Key('N', true);
	app.Key('F', true);
	app.Key(VK_F3);
	app.Key(VK_ESCAPE);
	app.WaitFor([] { return false; }, 700);
	CHECK_FALSE(app.Telling());			// 式の誤りの理由も出てこない
	CHECK(app.Covered());
	CHECK(CaptureGuard::Actual(hwnd) == false);		// 本文を外したら、本人の画面には必ず出す
	CHECK_FALSE(visible(app.Part(panelPart)));
	app.Resize(960, 500);
	CHECK_FALSE(visible(app.Part(findPart)));
	CHECK(app.window.Count() == 2);
	CHECK_FALSE(visible(app.window.Current().Window()));
	CHECK(app.Text() == "xfile 2");

	SUBCASE("閉じるときは、ファイル名を出さずに確かめる。やめれば、知らせに戻る") {
		app.PressCurtain(0);
		CHECK(app.Height(sheetPart) < withName);
		app.Answer(2);
		CHECK(app.Covered());
		SendMessageW(hwnd, WM_CLOSE, 0, 0);
		app.Answer(0);
		CHECK(app.window.Window() == nullptr);
		CHECK(ReadBytes(paths[1]) == "xfile 2");
	}
	SUBCASE("利用者が選べば、相手から見える状態で開く") {
		app.PressCurtain(1);
		CHECK_FALSE(app.Covered());
		CHECK(visible(app.window.Current().Window()));
		CHECK(app.EyeTip(1) == "相手から見えています");
	}
	SUBCASE("また隠せるようになれば、手前に来たときに戻す") {
		SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
		if (!guard->Hidden()) {
			MESSAGE("この環境では隠せないので、戻るところは調べられない");
			return;
		}
		CHECK_FALSE(app.Covered());
		CHECK(visible(app.window.Current().Window()));
		CHECK(visible(app.Part(tabPart)));
		CHECK(visible(app.Part(statusPart)));
		CHECK(visible(app.SearchField()));
		CHECK(app.WaitFor([&] { return app.Told() == "[ が閉じられていません"; }));
		app.Type(L"y");
		CHECK(app.Text() == "xyfile 2");
	}
}

TEST_CASE("隠せない間は、保存できずに控えが残っても、その場所を出さない") {
	if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
		MESSAGE("Wineは、ほかのソフトが断った範囲にも書けるので、途中の失敗を確かめられない");
		return;
	}
	const auto path = NewFolder(L"backup") / L"a.txt";
	const auto temporary = NewFolder(L"backup temporary");
	std::string large;
	while (large.size() < 3 * 1024 * 1024) {
		large += "0123456789abcde\n";
	}
	WriteBytes(path, large);
	App app;
	app.window.Open({ path.wstring() });
	app.Type(L"x");
	// 削除を断って開き、2MB目から先への書き込みも断る。入れ替えられず、直接書き換えても、元に戻せない
	const HANDLE other = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	REQUIRE(other != INVALID_HANDLE_VALUE);
	OVERLAPPED at = {};
	at.Offset = 2 * 1024 * 1024;
	REQUIRE(LockFileEx(other, LOCKFILE_FAIL_IMMEDIATELY, 0, 1024, 0, &at));
	struct Redirect {	// 控えを置く一時フォルダーを変える
		std::wstring before = std::wstring(32767, L'\0');
		explicit Redirect(const std::filesystem::path &folder) {
			before.resize(GetEnvironmentVariableW(L"TMP", before.data(), static_cast<DWORD>(before.size())));
			SetEnvironmentVariableW(L"TMP", folder.c_str());
		}
		~Redirect() { SetEnvironmentVariableW(L"TMP", before.empty() ? nullptr : before.c_str()); }
	} redirect(temporary);
	{
		const Unsupported old(CaptureGuard::Support::OldWindows);
		guard->SetHidden(true);
		app.Pump();
	}
	REQUIRE(app.Covered());
	app.PressCurtain(0);
	app.Answer(0);
	CHECK(app.window.Window() != nullptr);
	CHECK_FALSE(std::filesystem::is_empty(temporary));		// 控えは残っている
	CHECK(app.Told().starts_with("保存できませんでした。"));
	CHECK(app.Told().find("元の内容は") == std::string::npos);
	UnlockFileEx(other, 0, 1024, 0, &at);
	CloseHandle(other);
}

TEST_CASE("帯から、例のとおりに、すべて置き換える。1回で元に戻り、改行の種類を保って保存する") {
	struct Case {
		const char *source;		// 改行は \n で書いておき、ファイルの種類に合わせる
		const wchar_t *search;
		const wchar_t *replacement;
		const char *want;
		int count;
	};
	constexpr Case cases[] = {
		{ "あ\n\nい\n\n\nう\n", LR"(^\r\n)", L"", "あ\nい\nう\n", 3 },						// 空行を消す
		{ "あ\nい\nう", LR"(\r\n)", L",", "あ,い,う", 2 },									// 行を1行につなぐ
		{ "a,b,c\nd\n", L",", LR"(\r\n)", "a\nb\nc\nd\n", 2 },								// カンマごとに改行する
		{ "2026/12/25 と 2027/01/02\n", LR"((\d{4})/(\d\d)/(\d\d))", L"$1-$2-$3", "2026-12-25 と 2027-01-02\n", 2 },
		{ "あ\n\nい\n", L"^", L"・", "・あ\n・\n・い\n", 3 },								// 行頭に印を付ける
		{ "あ  \nい\t\n　\n\nう", LR"(\s+$)", L"", "あ\nい\n\n\nう", 3 },					// 行末の空白を消す
		{ "a,b,c\nなし\nc,d\n", L"^[^,]*,", L"", "b,c\nなし\nd\n", 2 },						// 1列目を消す
		{ "a,b\nc,d", L"[^,]+", LR"("$0")", "\"a\",\"b\"\n\"c\",\"d\"", 4 },				// 引用符で囲む
	};
	for (const Eol eol : { Eol::CrLf, Eol::Lf }) {
		const auto folder = NewFolder(eol == Eol::CrLf ? L"replace crlf" : L"replace lf");
		App app;
		app.Key('R', true);
		app.PressRegex();
		for (const Case &c : cases) {
			CAPTURE(static_cast<int>(eol));
			CAPTURE(c.source);
			const auto path = folder / (std::to_wstring(&c - cases) + L".txt");
			const std::string source = codec::WithEol(c.source, eol);
			const std::string want = codec::WithEol(c.want, eol);
			WriteBytes(path, source);
			app.window.Open({ path.wstring() });
			app.FillSearch(c.search);
			app.FillReplacement(c.replacement);
			app.CheckCount("1/" + std::to_string(c.count));
			app.ReplaceAll();
			CHECK(app.Told() == std::to_string(c.count) + "件を置き換えました");
			CHECK(app.Text() == want);
			if (eol == Eol::Lf) {
				SetFocus(app.window.Current().Window());	// 入力欄からでも、本文からでも、元に戻せる
			}
			app.Key('Z', true);
			CHECK(app.Text() == source);
			CHECK_FALSE(app.window.Current().Modified());
			CHECK_FALSE(app.Telling());
			app.Key('Y', true);
			CHECK(app.Text() == want);
			app.Key('S', true);
			CHECK(ReadBytes(path) == want);
			CHECK(app.window.Current().Format().eol == eol);
		}
	}
}

TEST_CASE("帯を、キーで開いて閉じる。読んでいた所を見失わない") {
	const auto path = NewFolder(L"bar") / L"a.txt";
	std::string text;
	for (int i = 1; i <= 300; i++) {
		text += "line " + std::to_string(i) + "\r\n";
	}
	WriteBytes(path, text);
	App app;
	app.window.Open({ path.wstring() });
	const HWND hwnd = app.window.Window();
	const Document &document = app.window.Current();
	const RECT before = app.Area(document.Window());
	document.Send(SCI_SETFIRSTVISIBLELINE, 100);
	const auto check = [&](int height) {
		CHECK(app.Bar().Height() == height);
		CHECK((IsWindowVisible(app.Part(findPart)) != FALSE) == (height > 0));
		const RECT body = app.Area(document.Window());
		CHECK(body.top == before.top + Scale(hwnd, height));
		CHECK(body.bottom == before.bottom);
		CHECK(document.Send(SCI_GETFIRSTVISIBLELINE) == 100);
		CHECK(GetFocus() == (height > 0 ? app.SearchField() : document.Window()));
	};
	check(0);
	app.Key('F', true);
	check(36);
	app.Key('R', true);
	check(68);
	app.Key('F', true);
	check(36);
	app.Key('H', true);
	check(68);
	CHECK(app.Count().empty());	// 言葉がなければ、件数を出さない
	app.Key(VK_ESCAPE);
	check(0);

	// 選んだ言葉が見えていれば、端の行にあっても動かさない
	for (const int row : { 0, 1 }) {
		const LRESULT start = document.Send(SCI_POSITIONFROMLINE, static_cast<WPARAM>(100 + row));
		app.Select(start, start + 8);
		document.Send(SCI_SETFIRSTVISIBLELINE, 100);
		app.Key('F', true);
		check(36);
		CHECK(app.Bar().Search() == "line " + std::to_string(101 + row));
		app.CheckCount("1/1");
		app.Key(VK_ESCAPE);
		check(0);
	}

	// 帯の × と、面の外を押す
	app.Key('F', true);
	app.Press(app.Places().close);
	check(0);
	app.Resize(300, 500);
	document.Send(SCI_SETFIRSTVISIBLELINE, 100);
	const auto panel = [&] { return IsWindowVisible(app.Part(conditionPart)) != FALSE; };
	app.Key('F', true);
	app.Press(app.Places().conditions[0]);
	REQUIRE(panel());
	int windows = 0;		// 帯も面も、別の窓にしない
	EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM number) {
		*reinterpret_cast<int *>(number) += IsWindowVisible(window) ? 1 : 0;
		return TRUE;
	}, reinterpret_cast<LPARAM>(&windows));
	CHECK(windows == 1);
	app.Click(document.Window(), MAKELPARAM(100, 200));
	CHECK_FALSE(panel());
	CHECK(app.Bar().IsOpen());

	// Escは、確認の面、条件の面、帯の順に閉じる
	app.FillSearch(L"line 105");
	for (const HWND window : { app.SearchField(), document.Window() }) {
		app.Press(app.Places().conditions[0]);
		SetFocus(window);
		app.Key('J', true);
		REQUIRE(app.Asking());
		app.Key(VK_ESCAPE);
		CHECK_FALSE(app.Asking());
		CHECK(panel());
		CHECK(GetFocus() == window);
		app.Key(VK_ESCAPE);
		CHECK_FALSE(panel());
		CHECK(app.Bar().IsOpen());
		CHECK(GetFocus() == window);
	}
	app.Key(VK_PROCESSKEY);		// 日本語の変換に使われたキー
	CHECK(app.Bar().IsOpen());
	app.Key(VK_ESCAPE);
	CHECK_FALSE(app.Bar().IsOpen());
	CHECK(GetFocus() == document.Window());
	CHECK(app.Selected() == "line 105");
	CHECK(app.Painted(document, Document::matchIndicator) == 0);
	CHECK(app.Painted(document, Document::currentIndicator) == 0);

	// ほかの窓へ移って戻っても、入力欄にいる
	app.Key('R', true);
	SetFocus(app.ReplacementField());
	const HWND other = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
	SetActiveWindow(other);
	CHECK(GetFocus() != app.ReplacementField());
	SetActiveWindow(hwnd);
	CHECK(GetFocus() == app.ReplacementField());
	DestroyWindow(other);
}

TEST_CASE("打つたびに塗り、数え、最初の一致へ移る") {
	App app;
	app.Type(L"ab AB\ncab\nxyz ab\nあああ");
	app.Select(0, 0);
	const Document &document = app.window.Current();
	const auto at = [&](const std::string &count, LRESULT start, const std::string &selected) {
		app.CheckCount(count);
		CHECK(document.Send(SCI_GETSELECTIONSTART) == start);
		CHECK(app.Selected() == selected);
		CHECK(app.Painted(document, Document::currentIndicator) == 1);
	};
	app.Key('F', true);
	app.Type(L"c");
	at("1/1", 7, "c");
	app.Type(L"a");
	at("1/1", 7, "ca");
	app.Key(VK_BACK);
	app.Key(VK_BACK);
	CHECK(app.Count().empty());
	CHECK(document.Send(SCI_GETCURRENTPOS) == 0);	// 消したら、元の所へ戻る
	app.Type(L"ab");
	at("1/4", 0, "ab");
	CHECK(app.Painted(document, Document::matchIndicator) == 4);

	app.Key(VK_F3);
	at("2/4", 3, "AB");
	CHECK(GetFocus() == app.SearchField());
	app.Key(VK_RETURN);
	at("3/4", 8, "ab");
	app.Key(VK_RETURN, false, true);
	at("2/4", 3, "AB");
	app.Press(app.Places().next);
	app.Press(app.Places().next);
	at("4/4", 16, "ab");
	CHECK_FALSE(app.Telling());
	app.Key(VK_F3);
	at("1/4", 0, "ab");
	CHECK_FALSE(app.Telling());		// 知らせると、1行目の一致が、その下に隠れる
	app.Key(VK_F3, false, true);
	at("4/4", 16, "ab");
	CHECK(app.Told() == "末尾に戻りました");
	app.Press(app.Places().previous);
	at("3/4", 8, "ab");
	CHECK_FALSE(app.Telling());

	// 条件を変えても、その場で探し直す
	app.Press(app.Places().conditions[1]);		// 単語
	at("3/3", 16, "ab");
	app.Press(app.Places().conditions[0]);		// 大小区別
	at("2/2", 16, "ab");
	app.Press(app.Places().conditions[0]);
	app.Press(app.Places().conditions[1]);
	app.CheckCount("3/4");

	// 本文にいるときに押しても、続けて押したEnterで、一致が消えない
	SetFocus(document.Window());
	app.Press(app.Places().next);
	at("4/4", 16, "ab");
	app.Key(VK_RETURN);
	at("1/4", 0, "ab");

	// 自分でカーソルを動かすか、本文を変えると、どれの上にもいない
	SetFocus(document.Window());
	app.Select(5, 5);
	UpdateWindow(document.Window());
	app.CheckCount("–/4");
	CHECK(app.Painted(document, Document::currentIndicator) == 0);
	app.Type(L"ab");
	app.CheckCount("–/5");

	// なければ知らせ、言葉を変えると消す
	app.FillSearch(L"ない");
	CHECK(app.Count() == "0/0");
	CHECK_FALSE(app.Telling());
	app.Key(VK_RETURN);
	CHECK(app.Told() == "見つかりません");
	app.FillSearch(L"あ");
	CHECK_FALSE(app.Telling());
	app.CheckCount("1/3");

	// 矢印で、前に検索した言葉に戻る
	app.Key(VK_UP);
	CHECK(app.Bar().Search() == "ない");
	CHECK(app.Count() == "0/0");
	app.Key(VK_UP);
	CHECK(app.Bar().Search() == "ab");
	CHECK(app.Count().ends_with("/5"));
	CHECK(app.Painted(document, Document::matchIndicator) == 4);	// 隣り合う2つは、つながる
	app.Key(VK_DOWN);
	app.Key(VK_DOWN);
	CHECK(app.Bar().Search() == "あ");

	// 1つずつ置き換える
	app.Key('R', true);
	app.FillReplacement(L"い");
	app.Key(VK_RETURN);
	app.Press(app.Places().replace);
	app.CheckCount("1/1");
	CHECK(app.Text().ends_with("いいあ"));
	app.Press(app.Places().replace);
	CHECK(app.Text().ends_with("いいい"));
	CHECK(app.Told() == "見つかりません");
	app.CheckCount("0/0");
	app.Key('Z', true);
	app.Key('Z', true);
	CHECK(app.Text().ends_with("いああ"));
	app.Key('Y', true);
	CHECK(app.Text().ends_with("いいあ"));
	// 欄を直した後の「元に戻す」は、欄に効く
	app.Type(L"x");
	app.Key('Z', true);
	CHECK(app.Bar().Replacement() != "いx");
	CHECK(app.Text().ends_with("いいあ"));
}

TEST_CASE("欄での「元に戻す」は、置き換えた分だけを戻す") {
	App app;
	app.Type(L"前に書いた文 ab\n");
	const std::string text = app.Text();
	app.Key('R', true);
	app.FillSearch(L"ab");
	app.FillReplacement(L"cd");
	app.ReplaceAll();
	app.Key('Z', true);
	CHECK(app.Text() == text);
	app.Key('Z', true, true);
	CHECK(app.Text() == "前に書いた文 cd\r\n");
	app.Key('Z', true);
	app.Key('Z', true);
	CHECK(app.Text() == text);		// 置き換える前に書いた文は、消えない

	// 置き換えた後に、本文に書いたとき
	const auto write = [&](const wchar_t *added) {
		SetFocus(app.window.Current().Window());
		app.Select(app.window.Current().Send(SCI_GETLENGTH), app.window.Current().Send(SCI_GETLENGTH));
		app.Type(added);
		return app.Text();
	};
	app.FillReplacement(L"ef");
	app.ReplaceAll();
	std::string written = write(L"後から書いた文");
	SetFocus(app.SearchField());
	app.Key('Z', true);
	CHECK(app.Text() == written);

	app.FillSearch(L"ef");
	app.ReplaceAll();
	written = app.Text();
	app.Key(VK_ESCAPE);
	app.Key('F', true);
	app.Key('Z', true);
	CHECK(app.Text() == written);		// 帯を開き直したら、もう欄に効く
	app.Key(VK_ESCAPE);
	written = write(L"帯を閉じて書いた文");
	app.Key('F', true);
	app.Key('Z', true);
	CHECK(app.Text() == written);
	app.Key(VK_ESCAPE);
	app.Key('Z', true);
	CHECK(app.Text() != written);		// 本文にいれば、いつもどおり
}

TEST_CASE("本文で変換している途中に、帯のボタンかF3を押すと、先に確定する") {
	App app;
	app.Type(L"会議は会議室で。\nここに書く：");
	app.Key('R', true);
	app.FillSearch(L"会議");
	app.FillReplacement(L"打合せ");
	const Document &document = app.window.Current();
	std::string want = app.Text();
	const auto press = [&](const std::function<void()> &action) {
		SetFocus(document.Window());
		app.Select(document.Send(SCI_GETLENGTH), document.Send(SCI_GETLENGTH));
		if (!Compose(document.Window(), L"きょう")) {
			MESSAGE("この環境では、変換を試せない");
			return;
		}
		action();
		Commit(document.Window());
		want += "きょう";
		CHECK(app.Text() == want);
	};
	press([&] { app.Press(app.Places().next); });
	press([&] { app.Key(VK_F3); });
	press([&] { app.Press(app.Places().conditions[0]); });
	want = "打合せは打合せ室で。" + want.substr(want.find("\r\n"));
	press([&] { app.ReplaceAll(); });
}

TEST_CASE("本文で選んでいる所を、検索の言葉か、選択範囲にする") {
	App app;
	app.Type(L"a.b(c) x a.b(c)\n12 34\n56 78\n90");
	const Document &document = app.window.Current();
	const std::string text = app.Text();
	const auto open = [&](LRESULT anchor, LRESULT caret) {
		SetFocus(document.Window());
		app.Select(anchor, caret);
		app.Key('F', true);
		CHECK(GetFocus() == app.SearchField());
	};
	const auto scoped = [&] { return app.Bar().Checked().scope; };

	open(9, 15);
	CHECK(app.Bar().Search() == "a.b(c)");
	app.CheckCount("2/2");
	CHECK(app.Selected() == "a.b(c)");
	app.PressRegex();
	CHECK(app.Count() == "0/0");
	open(15, 9);
	CHECK(app.Bar().Search() == R"(a\.b\(c\))");		// その文字そのものに一致させる
	app.CheckCount("2/2");
	open(0, 0);
	CHECK(app.Bar().Search() == R"(a\.b\(c\))");
	CHECK(app.Bar().Checked() == FindBar::Conditions{ .regex = true });

	// 今の一致を選んでいるだけなら、式を残す
	app.FillSearch(LR"(\d+)");
	app.Key(VK_RETURN);
	app.CheckCount("2/5");
	app.Key(VK_ESCAPE);
	CHECK(app.Selected() == "34");
	app.Key('F', true);
	CHECK(app.Bar().Search() == R"(\d+)");
	app.CheckCount("2/5");

	// 複数行なら、選択範囲にする。言葉は変えず、移りもしない
	open(17, 29);
	CHECK(scoped());
	CHECK(app.Bar().Search() == R"(\d+)");
	app.CheckCount("–/4");
	CHECK(app.Selected() == "12 34\r\n56 78");
	app.Key(VK_RETURN);
	app.CheckCount("1/4");
	app.Key('R', true);
	app.FillReplacement(L"-");
	app.ReplaceAll();
	CHECK(app.Told() == "4件を置き換えました");
	CHECK(app.Text() == "a.b(c) x a.b(c)\r\n- -\r\n- -\r\n90");
	app.Key('R', true);		// 入力欄にいるときは、言葉も範囲も変えない
	CHECK(scoped());
	CHECK(app.Bar().Search() == R"(\d+)");
	app.Key('Z', true);
	CHECK(app.Text() == text);
	// 帯を開いたまま本文を触り、キーで戻っても、範囲は外れない。複数行を選び直せば、新しい範囲になる
	open(0, 0);
	CHECK(scoped());
	app.CheckCount("–/4");
	open(17, 19);
	CHECK(scoped());
	CHECK(app.Bar().Search() == "12");
	app.CheckCount("1/1");
	open(24, 33);
	CHECK(scoped());
	app.CheckCount("0/0");
	open(17, 29);
	app.Key(VK_ESCAPE);
	CHECK_FALSE(scoped());		// 閉じると外れ、選んだまま開き直せば、またオンになる
	app.Key('F', true);
	CHECK(scoped());
	app.PressScope();			// オフにしただけなら、選んだ所は残る。もう一度押せば、そこが範囲になる
	CHECK_FALSE(scoped());
	CHECK(app.Selected() == "12 34\r\n56 78");
	app.PressScope();
	CHECK(scoped());
	app.PressScope();
	open(0, 0);
	CHECK_FALSE(scoped());

	// 「選択範囲」のボタン。選んでいなければ、オンにならない
	app.PressScope();
	CHECK_FALSE(scoped());
	app.FillSearch(LR"(\d)");
	app.PressScope();
	CHECK_FALSE(scoped());		// 選んでいるのは、今の一致
	app.CheckCount("1/10");
	app.Select(20, 26);			// 34 改行 56
	app.PressScope();
	CHECK(scoped());
	app.CheckCount("1/4");
	CHECK(app.Selected() == "3");
	app.PressScope();
	CHECK_FALSE(scoped());
	app.CheckCount("3/10");

	// 長すぎるものは、入れない
	const std::string longest(FindBar::longest + 1, 'a');
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(longest.c_str()));
	open(0, static_cast<LRESULT>(longest.size()));
	CHECK(app.Bar().Search() == R"(\d)");
	CHECK_FALSE(scoped());
	open(1, static_cast<LRESULT>(longest.size()));
	CHECK(app.Bar().Search().size() == FindBar::longest);
}

TEST_CASE("タブを切り替えたら、新しい本文で探し直す") {
	const auto folder = NewFolder(L"find tabs");
	const auto a = folder / L"a.txt";
	const auto b = folder / L"b.txt";
	WriteBytes(a, "ab ab\r\n");
	WriteBytes(b, "x ab\r\nab\r\nab\r\n");
	App app;
	app.window.Open({ a.wstring(), b.wstring() });
	const Document *document = &app.window.Current();
	app.Key('R', true);
	app.Type(L"ab");
	app.CheckCount("1/3");
	app.Select(0, 8);
	app.PressScope();
	app.CheckCount("1/2");
	const HWND field = GetFocus();
	CHECK(field == app.SearchField());

	app.Key(VK_TAB, true);
	app.CheckCount("–/2");
	CHECK_FALSE(app.Bar().Checked().scope);
	app.Key(VK_TAB, true);
	CHECK(app.Bar().Checked().scope);		// 戻れば、範囲も戻る
	app.CheckCount("–/2");
	app.Key(VK_TAB, true);
	CHECK_FALSE(app.Bar().Checked().scope);
	CHECK(GetFocus() == field);
	CHECK(app.window.Current().Send(SCI_GETSELECTIONEND) == 0);		// 移りはしない
	CHECK(app.Painted(app.window.Current(), Document::matchIndicator) == 2);
	CHECK(app.Painted(*document, Document::matchIndicator) == 0);
	CHECK(app.Painted(*document, Document::currentIndicator) == 0);
	app.Key(VK_F3);
	app.CheckCount("1/2");
	app.window.Current().Send(SCI_ADDTEXT, 1, reinterpret_cast<LPARAM>("x"));
	app.Key('W', true);		// 確認の面を挟んでも、入力欄に戻る
	app.Answer(2);
	CHECK(GetFocus() == field);
	app.Run(Command::Undo);

	// 閉じる、開き直す、書き方を変えて保存する
	app.Key('W', true);
	CHECK(app.window.Count() == 1);
	app.CheckCount("–/2");
	app.PressScope();
	app.CheckCount("–/3");
	CHECK(GetFocus() == field);
	WriteBytes(b, "x ab\r\nab\r\n");
	app.Select(0, 8);
	app.PressScope();
	CHECK(app.Bar().Checked().scope);
	app.Run(Command::ReopenUtf8);
	app.CheckCount("–/2");
	CHECK_FALSE(app.Bar().Checked().scope);
	app.Key(VK_F3);
	app.CheckCount("1/2");
	dialog.paths = { b.wstring() };
	dialog.encoding = L"UTF-16";
	dialog.eol = L"LF";
	app.Key('S', true, true);
	CHECK(app.window.Current().Format() == Format{ Encoding::Utf16Le, true, Eol::Lf });
	app.CheckCount("–/2");
	app.PressRegex();
	app.FillReplacement(LR"(1\r\n2)");
	app.ReplaceAll();
	CHECK(app.Text() == "x 1\n2\n1\n2\n");		// 今の改行の種類で入る
	app.Key('S', true);

	// 新しいタブでは、すぐに書き始められる
	app.Key('N', true);
	CHECK(GetFocus() == app.window.Current().Window());
	app.Type(L"1");
	app.FillSearch(L"1");
	app.CheckCount("1/1");
	app.Key(VK_TAB, true);
	app.CheckCount("–/2");
	app.ReplaceAll();
	CHECK(app.window.Current().Modified());
	app.Key(VK_TAB, true);
	app.Key('Z', true);		// 置き換えたのは、ほかのタブ
	CHECK(app.Text() == "1");

	// 最後の1つを閉じても、空の無題で続けられる
	app.FillSearch(L"1");
	for (int i = 0; i < 2; i++) {
		app.Key('W', true);
		app.Answer(1);
	}
	CHECK(app.window.Current().Blank());
	app.CheckCount("0/0");
	SetFocus(app.window.Current().Window());
	app.Type(L"1");
	app.CheckCount("–/1");
}

TEST_CASE("式の誤りは、打つのが止まってから理由を出す") {
	const auto path = NewFolder(L"wrong") / L"a.txt";
	const std::string text = "ab ab\r\naaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab";
	WriteBytes(path, text);
	App app;
	app.window.Open({ path.wstring() });
	const auto reason = [&](const std::string &expected) {
		app.WaitFor([&] { return app.Told() == expected; });
		CHECK(app.Told() == expected);
	};
	app.Key('R', true);
	app.PressRegex();
	app.Type(L"(a");
	const ULONGLONG typed = GetTickCount64();
	CHECK(app.Count() == "誤り");
	CHECK_FALSE(app.Telling());
	reason("( が閉じられていません");
	CHECK(GetTickCount64() - typed >= 400);
	CHECK(app.Area(app.Part(noticePart)).top == app.Area(app.Part(findPart)).bottom);
	app.Type(L"b");
	CHECK(app.Told() == "( が閉じられていません");	// 理由が同じなら、出したまま
	app.Key('S', true);
	CHECK(app.Told() == "( が閉じられていません");
	app.Type(L"[");
	CHECK_FALSE(app.Telling());
	reason("[ が閉じられていません");
	app.FillSearch(L"(ab");
	app.Key(VK_RETURN);
	CHECK(app.Told() == "( が閉じられていません");	// 探そうとしたら、すぐに出す
	app.Type(L")");
	CHECK_FALSE(app.Telling());
	app.CheckCount("1/3");

	// 置換の誤り。帯のどれかを変えると消える
	app.FillReplacement(L"$3");
	CHECK_FALSE(app.Telling());
	app.ReplaceAll();
	app.WaitFor([&] { return !app.Telling(); }, 700);
	CHECK(app.Told() == "$3 に当たる ( ) がありません");
	app.Key(VK_BACK);
	app.Type(L"3");
	for (const auto &button : { app.Places().replace, app.Places().replaceAll }) {
		app.Press(button);
		CHECK(app.Told() == "$3 に当たる ( ) がありません");
		CHECK(app.Text() == text);
		app.Type(L"x");
		CHECK_FALSE(app.Telling());
		app.Key(VK_BACK);
	}
	app.ReplaceAll();
	CHECK(app.Telling());
	app.Press(app.Places().conditions[0]);
	CHECK_FALSE(app.Telling());

	// 重すぎる式
	app.FillReplacement(L"x");
	app.FillSearch(L"(a+)+$");
	app.CheckCount("誤り");
	reason("式が重すぎるため止めました");
	app.ReplaceAll();
	CHECK(app.Told() == "式が重すぎるため止めました");
	CHECK(app.Text() == text);

	// 閉じると消える。閉じたまま探そうとしたら、しばらく出す
	app.FillSearch(L"*");
	reason("* + ? の前に文字がありません");
	app.Key(VK_BACK);
	app.Type(L"+");
	app.Key(VK_ESCAPE);
	app.WaitFor([&] { return app.Telling(); }, 700);
	CHECK_FALSE(app.Telling());
	app.Key(VK_F3);
	CHECK(app.Told() == "* + ? の前に文字がありません");
	CHECK_FALSE(app.Bar().IsOpen());
	CHECK(app.WaitFor([&] { return !app.Telling(); }));
	app.Key('F', true);
	CHECK(app.Count() == "誤り");
	reason("* + ? の前に文字がありません");
}

TEST_CASE("読み取り専用の本文では、探すだけ") {
	const auto path = NewFolder(L"read-only") / L"a.txt";
	WriteBytes(path, "\n\nabab\xFF\xFE\x81");		// どの文字コードとしても正しくない
	App app;
	app.window.Open({ path.wstring() });
	REQUIRE_FALSE(app.window.Current().Exact());
	const std::string text = app.Text();
	app.Key('R', true);
	app.Type(L"ab");
	app.CheckCount("1/2");
	CHECK(app.Told() == Utf8(readOnly));		// ボタンのある知らせは、打っても消えない
	app.Key(VK_F3);
	app.Key(VK_F3);
	CHECK(app.Told() == "先頭に戻りました");
	for (const auto &button : { app.Places().replace, app.Places().replaceAll }) {
		app.Press(button);
		CHECK(app.Told() == Utf8(readOnly));
		CHECK(app.Text() == text);
		app.Key(VK_F3);
		app.Key(VK_F3);
		CHECK(app.Told() == "先頭に戻りました");
	}
	app.Press(app.Places().replace);
	const auto menu = app.Menu([&] { app.PressNotice(readOnly, { L"文字コードを選ぶ" }, 0); });
	CHECK(menu.size() == 3);
}

TEST_CASE("帯を閉じていても、最後に検索した言葉で次へ移る") {
	App app;
	app.Type(L"\n\nab cd ab cd");
	const Document &document = app.window.Current();
	app.Key(VK_F3);			// まだ何も検索していない
	CHECK(app.Bar().IsOpen());
	CHECK(GetFocus() == app.SearchField());
	app.Key(VK_RETURN);		// 空のままでは、何も起こらない
	SetFocus(document.Window());
	app.Key(VK_F3);
	CHECK_FALSE(app.Telling());
	CHECK(GetFocus() == app.SearchField());
	app.Type(L"ab");
	app.CheckCount("1/2");
	app.Key(VK_ESCAPE);

	const auto press = [&](bool back, LRESULT start, const std::string &told) {
		app.Key(VK_F3, false, back);
		CHECK(app.Selected() == "ab");
		CHECK(document.Send(SCI_GETSELECTIONSTART) == start);
		CHECK(app.Told() == told);
		CHECK_FALSE(app.Bar().IsOpen());
		CHECK(GetFocus() == document.Window());
		CHECK(app.Painted(document, Document::matchIndicator) == 0);
		CHECK(app.Painted(document, Document::currentIndicator) == 0);
	};
	press(false, 10, "");
	press(false, 4, "先頭に戻りました");
	press(true, 10, "末尾に戻りました");
	press(true, 4, "");

	// ほかのタブでも
	app.Key('N', true);
	app.Key(VK_F3);
	CHECK(app.Told() == "見つかりません");
	app.Type(L"x ab");
	app.Key(VK_F3);
	CHECK(app.Selected() == "ab");
}

TEST_CASE("Chamemoleonについて") {
	constexpr int version[] = { APP_VERSION };
	CHECK(std::to_string(version[0]) + "." + std::to_string(version[1]) + "." + std::to_string(version[2]) == APP_VERSION_TEXT);

	App app;
	app.Key('F', true);
	int closed = 0;
	for (const auto &[width, height] : { SIZE{ 240, 200 }, SIZE{ 960, 500 } }) {
		app.Resize(width, height);
		for (const WPARAM key : { VK_RETURN, VK_SPACE, VK_ESCAPE }) {
			app.Run(Command::About);
			REQUIRE(app.Asking());
			const LONG shown = app.Height(sheetPart);
			app.Resize(width, 500);
			CHECK(app.Height(sheetPart) == shown);		// 狭くても、文もボタンも切れていない
			app.Resize(width, height);
			app.Key(key);
			closed += app.Asking() ? 0 : 1;
		}
	}
	CHECK(closed == 6);
	CHECK(app.Bar().IsOpen());
}

TEST_CASE("10MBを、すべて置き換える時間") {
	const auto path = NewFolder(L"large replace") / L"large.csv";
	std::string text;
	int count = 0;
	for (; text.size() < 10 * 1024 * 1024; count++) {
		text += std::to_string(10000 + count) + ",山田 太郎,2024/0" + std::to_string(count % 9 + 1) + "/01,東京都千代田区\r\n";
	}
	WriteBytes(path, text);
	App app;
	const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
	if (wine) {
		app.Run(Command::Wrap);		// Wineでは、折り返しの計算が遅すぎる
	}
	app.window.Open({ path.wstring() });
	app.Key('R', true);
	app.PressRegex();
	const auto measure = [&](const std::function<void()> &action) {
		const auto start = std::chrono::steady_clock::now();
		action();
		UpdateWindow(app.window.Current().Window());
		return static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
	};
	app.FillSearch(LR"((\d{4})/(\d\d)/(\d\d)");
	const int typed = measure([&] { app.Type(L")"); });
	CHECK(app.Count().starts_with("1/"));
	CHECK(app.Count().ends_with("…"));
	const int counted = measure([&] { app.CheckCount("1/" + std::to_string(count)); });
	app.FillReplacement(L"$1-$2-$3");
	const int replaced = measure([&] { app.Press(app.Places().replaceAll, false); });
	const int wrapped = measure([&] { app.Pump(); });		// 描いた後に少しずつ進む、折り返しの計算
	CHECK((wine || replaced < 1000));
	CHECK(app.Told() == std::to_string(count) + "件を置き換えました");
	std::string want = text;
	for (size_t at = 0; (at = want.find('/', at)) != want.npos; at++) {
		want[at] = '-';
	}
	CHECK((app.Text() == want));
	const int undone = measure([&] { app.Key('Z', true); });
	CHECK((app.Text() == text));
	app.FillSearch(LR"(\d)");
	app.CheckCount("6/1000000+");		// 元に戻した所から探す。多すぎれば、数えるのをやめる
	MESSAGE(count, "件。検索の1文字 ", typed, "ミリ秒、数え終わるまで ", counted, "ミリ秒、すべて置換 ", replaced, "ミリ秒（描いた後の折り返しの計算 ", wrapped, "ミリ秒）、元に戻す ", undone, "ミリ秒");
}

TEST_CASE("大きなファイルを開く時間。100MBでも、打って保存できる") {
	const auto path = NewFolder(L"large") / L"large.txt";
	const std::string line = "\xE3\x83\xBB\xE3\x81\xBE\xE3\x81\x9A\xE7\x8F\xBE\xE7\x8A\xB6\xE3\x81\xAE\xE8\xAA\xB2\xE9\xA1\x8C\xE3\x82\x92\xE5\x85\xB1\xE6\x9C\x89\xE3\x81\x99\xE3\x82\x8B\r\n";
	for (const size_t megabytes : { 10, 100 }) {
		std::string text;
		text.reserve((megabytes + 1) * 1024 * 1024);
		while (text.size() < megabytes * 1024 * 1024) {
			text += line;
		}
		WriteBytes(path, text);
		App app;
		const auto start = std::chrono::steady_clock::now();
		app.window.Open({ path.wstring() });
		UpdateWindow(app.window.Current().Window());
		const std::chrono::duration<double, std::milli> opened = std::chrono::steady_clock::now() - start;
		CHECK(app.window.Current().Send(SCI_GETLENGTH) == static_cast<LRESULT>(text.size()));
		app.Type(L"x");
		UpdateWindow(app.window.Current().Window());
		const std::chrono::duration<double, std::milli> typed = std::chrono::steady_clock::now() - start - opened;
		SendMessageW(app.window.Window(), WM_COMMAND, static_cast<WPARAM>(Command::Save), 0);
		CHECK_FALSE(app.window.Current().Modified());
		CHECK(std::filesystem::file_size(path) == text.size() + 1);
		MESSAGE(megabytes, "MB：開いて描くまで ", static_cast<int>(opened.count()), "ミリ秒、次の1文字まで ", static_cast<int>(typed.count()), "ミリ秒");
	}
}

int main(int count, char **arguments) {
	SetConsoleOutputCP(CP_UTF8);
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	root = std::filesystem::temp_directory_path() / (L"window_test " + std::to_wstring(GetCurrentProcessId()));
	std::error_code ignored;
	std::filesystem::remove_all(root, ignored);		// 前に途中で止まったときのもの
	std::filesystem::create_directories(root);

	static DialogFactory factory;
	DWORD cookies[2] = {};
	const CLSID ids[] = { CLSID_FileOpenDialog, CLSID_FileSaveDialog };
	for (int i = 0; i < 2; i++) {
		if (FAILED(CoRegisterClassObject(ids[i], &factory, CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &cookies[i]))) {
			return 1;
		}
	}

	int result = 0;
	{
		CaptureGuard captureGuard([] { return support; });
		guard = &captureGuard;
		doctest::Context context(count, arguments);
		result = context.run();
	}

	for (const DWORD cookie : cookies) {
		CoRevokeClassObject(cookie);
	}
	std::filesystem::remove_all(root, ignored);
	Scintilla_ReleaseResources();
	OleUninitialize();
	return result;
}
