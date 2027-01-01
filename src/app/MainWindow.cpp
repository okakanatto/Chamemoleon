#include "MainWindow.hpp"

#include "Cp932.hpp"
#include "Resource.h"

#include <windowsx.h>
#include <Scintilla.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t appName[] = L"Chamemoleon";
constexpr wchar_t unsaved[] = L"保存していない変更があります";
constexpr wchar_t quit[] = L"やめる";
constexpr wchar_t about[] = L"Chamemoleon " TEXT(APP_VERSION_TEXT) L"\n\n"
	L"Scintilla 5.6.9（変更を加えて使用）\nCopyright 1998-2021 by Neil Hodgson\n"
	L"PCRE2 10.50\nCopyright (c) 1997-2007 University of Cambridge\nCopyright (c) 2007-2024 Philip Hazel";

// 96dpiでの値。大きさは、タイトルバーと枠を除いた中身のもの
constexpr int border = 4;			// 本文の左右と下
constexpr int above = 9;			// 本文の上の空き
constexpr SIZE smallest = { 240, 200 };
constexpr SIZE initial = { 960, 700 };
constexpr SIZE beside = { 420, 600 };	// 最大化したまま、初めて最前面にしたとき
constexpr size_t shownNames = 3;	// 閉じるときの確認に出すファイル名の数

constexpr UINT checkedMessage = WM_APP + 1;		// CheckFile が終わった。lParam は、待っているものと同じかを確かめるために使う
constexpr UINT_PTR reasonTimer = 1;
constexpr UINT reasonDelay = 500;	// 式の誤りの理由を、打つのが止まってから出すまでの間。ミリ秒

constexpr ACCEL accelerators[] = {
	{ FVIRTKEY | FCONTROL, 'N', static_cast<WORD>(Command::New) },
	{ FVIRTKEY | FCONTROL | FSHIFT, 'N', static_cast<WORD>(Command::NewWindow) },
	{ FVIRTKEY | FCONTROL, 'O', static_cast<WORD>(Command::Open) },
	{ FVIRTKEY | FCONTROL, 'S', static_cast<WORD>(Command::Save) },
	{ FVIRTKEY | FCONTROL | FSHIFT, 'S', static_cast<WORD>(Command::SaveAs) },
	{ FVIRTKEY | FCONTROL, VK_TAB, static_cast<WORD>(Command::NextTab) },
	{ FVIRTKEY | FCONTROL | FSHIFT, VK_TAB, static_cast<WORD>(Command::PreviousTab) },
	{ FVIRTKEY | FCONTROL, 'W', static_cast<WORD>(Command::CloseTab) },
	{ FVIRTKEY | FCONTROL, VK_F4, static_cast<WORD>(Command::CloseTab) },
	{ FVIRTKEY | FCONTROL, 'F', static_cast<WORD>(Command::Find) },
	{ FVIRTKEY | FCONTROL, 'R', static_cast<WORD>(Command::Replace) },
	{ FVIRTKEY | FCONTROL, 'H', static_cast<WORD>(Command::Replace) },
	{ FVIRTKEY, VK_F3, static_cast<WORD>(Command::FindNext) },
	{ FVIRTKEY | FSHIFT, VK_F3, static_cast<WORD>(Command::FindPrevious) },
	{ FVIRTKEY | FCONTROL, 'J', static_cast<WORD>(Command::GoToLine) },
	{ FVIRTKEY | FCONTROL, 'G', static_cast<WORD>(Command::GoToLine) },
	{ FVIRTKEY | FCONTROL, '0', static_cast<WORD>(Command::ResetSize) },
	{ FVIRTKEY | FCONTROL | FSHIFT, 'P', static_cast<WORD>(Command::Pin) },
	{ FVIRTKEY, VK_F10, static_cast<WORD>(Command::Menu) },
	// 元に戻す、切り貼り、すべて選択は、本文と入力欄がそれぞれ自分で受ける
};

// 「キー操作の一覧」に出す名前。Settings::Shortcut と同じ並び
constexpr const wchar_t *shortcutNames[Settings::shortcutCount] = { L"文字送りの開始・停止", L"遅く", L"速く", L"前の見出しへ", L"次の見出しへ", L"先頭へ", L"最小化・元に戻す" };
// メニューに出ないキー
constexpr wchar_t otherKeys[] = L"\nこの窓の中で効くキー\nCtrl+Shift+P\t最前面のオン・オフ\nCtrl+ホイール\t文字の大きさ\nCtrl+0\t文字の大きさを100%に\n"
	L"Ctrl+Shift+ホイール\t透明度\nCtrl+Tab\t次のタブ\nCtrl+Shift+Tab\t前のタブ\nCtrl+W\tタブを閉じる\nF3\t次を検索\nShift+F3\t前を検索\n"
	L"Ctrl+E\t行の切り取り\nCtrl+Shift+E\t行の削除\nCtrl+I\t行の複製\nTab\t字下げ\nShift+Tab\t字下げを戻す\nAlt+ドラッグ\t矩形選択\nF10\tメニュー";
constexpr int speedStep = 20;		// キーで変える、文字送りの速さ

constexpr ULONG_PTR filesMark = 0x43686D66;		// ほかの窓から渡されたファイルの目印。WM_COPYDATA は、どのプロセスからも届く
constexpr DWORD longestFiles = 1024 * 1024;		// その長さの上限。バイト
constexpr DWORD darkFrame = 20;		// DWMWA_USE_IMMERSIVE_DARK_MODE。古いヘッダーにはない
constexpr int cascade = 24;			// 同じ場所にほかの窓があるとき、ずらす幅

HWND Create(HINSTANCE instance, WNDPROC procedure, DWORD extended) {
	const auto icon = [instance](int width, int height) {
		return static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(width), GetSystemMetrics(height), LR_SHARED));
	};
	WNDCLASSEXW windowClass = {};
	windowClass.cbSize = sizeof windowClass;
	windowClass.lpfnWndProc = procedure;
	windowClass.hInstance = instance;
	windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	windowClass.hIcon = icon(SM_CXICON, SM_CYICON);
	windowClass.hIconSm = icon(SM_CXSMICON, SM_CYSMICON);
	windowClass.lpszClassName = appName;
	RegisterClassExW(&windowClass);		// 2つ目からは、もうあるので失敗する
	// WS_EX_APPWINDOW は、最前面の間に WS_EX_NOACTIVATE を付けても、タスクバーに残すため
	return CreateWindowExW(WS_EX_ACCEPTFILES | WS_EX_APPWINDOW | extended, appName, appName, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
		CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, instance, nullptr);
}

// 中身がこの大きさになる、窓全体の大きさ
SIZE OuterSize(HWND hwnd, SIZE inner) {
	RECT area = { 0, 0, Scale(hwnd, inner.cx), Scale(hwnd, inner.cy) };
	AdjustWindowRectExForDpi(&area, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE,
		static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)), GetDpiForWindow(hwnd));
	return { area.right - area.left, area.bottom - area.top };
}

RECT WorkArea(HMONITOR screen) {
	MONITORINFO monitor = {};
	monitor.cbSize = sizeof monitor;
	GetMonitorInfoW(screen, &monitor);
	return monitor.rcWork;
}

// いちばん近い画面に収めて置く。窓の枠は、見える所より少し外にあるので、その分のはみ出しは直さない
void Put(HWND hwnd, const RECT &area) {
	RECT room = WorkArea(MonitorFromRect(&area, MONITOR_DEFAULTTONEAREST));
	const LONG spare = Scale(hwnd, 16);
	room = { room.left - spare, room.top, room.right + spare, room.bottom + spare };
	const LONG width = std::min(area.right - area.left, room.right - room.left);
	const LONG height = std::min(area.bottom - area.top, room.bottom - room.top);
	SetWindowPos(hwnd, nullptr, std::clamp(area.left, room.left, room.right - width), std::clamp(area.top, room.top, room.bottom - height), width, height,
		SWP_NOZORDER | SWP_NOACTIVATE);
}

void Put(HWND hwnd, const Placement &place) {
	const POINT inside = { place.left + Scale(hwnd, 16), place.top + Scale(hwnd, 16) };
	if (MonitorFromPoint(inside, MONITOR_DEFAULTTONEAREST) != MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)) {
		// 拡大率の違う画面なら、ここで変わる。いちばん小さくして動かす。大きいままだと、さらに隣の画面にあるとみなされることがある
		SetWindowPos(hwnd, nullptr, place.left, place.top, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	const SIZE size = OuterSize(hwnd, { place.width, place.height });
	Put(hwnd, RECT{ place.left, place.top, place.left + size.cx, place.top + size.cy });
}

// 同じ場所にほかの窓があれば、重なって見えなくならないよう、ずらす。最前面の窓とは、空いている側へ離す。動かしたら true
bool Cascade(HWND hwnd) {
	RECT area = {};
	GetWindowRect(hwnd, &area);
	const RECT first = area;
	for (HWND other = nullptr; (other = FindWindowExW(nullptr, other, appName, nullptr)) != nullptr;) {
		RECT each = {};
		RECT shared = {};
		if (other == hwnd || !IsWindowVisible(other) || !GetWindowRect(other, &each)) {
			continue;
		}
		if (Topmost(other) && IntersectRect(&shared, &area, &each)) {
			const RECT work = WorkArea(MonitorFromWindow(other, MONITOR_DEFAULTTONEAREST));
			OffsetRect(&area, work.right - each.right > each.left - work.left ? work.right - area.right : work.left - area.left, 0);
		} else if (each.left == area.left && each.top == area.top) {
			OffsetRect(&area, Scale(hwnd, cascade), Scale(hwnd, cascade));
			other = nullptr;		// ずらした先にもないか、初めから見直す
		}
	}
	if (EqualRect(&area, &first)) {
		return false;
	}
	Put(hwnd, area);
	return true;
}

// 今いる画面の中央に、最初の大きさで置く。入りきらなければ、画面に合わせる
void Center(HWND hwnd) {
	const RECT work = WorkArea(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
	const SIZE size = OuterSize(hwnd, initial);
	const LONG width = std::min(size.cx, work.right - work.left);
	const LONG height = std::min(size.cy, work.bottom - work.top);
	const LONG left = (work.left + work.right - width) / 2;
	const LONG top = (work.top + work.bottom - height) / 2;
	Put(hwnd, RECT{ left, top, left + width, top + height });
}

// Windowsが返した理由
std::wstring Reason(DWORD error) {
	wchar_t text[512];
	DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
		text, static_cast<DWORD>(std::size(text)), nullptr);
	while (length > 0 && text[length - 1] <= L' ') {
		length--;		// 末尾の改行
	}
	return { text, length };
}

// 正規表現で、その文字そのものに一致するように書く
std::string Escaped(std::string_view text) {
	std::string pattern;
	for (const char each : text) {
		if (std::string_view("\\^$.|?*+()[]{}").find(each) != std::string_view::npos) {
			pattern += '\\';
		}
		pattern += each;
	}
	return pattern;
}

std::wstring FullPath(const std::wstring &path) {
	std::wstring full(GetFullPathNameW(path.c_str(), 0, nullptr, nullptr), L'\0');
	full.resize(GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr));
	return full;
}

std::wstring FolderOf(const std::wstring &path) {
	return path.substr(0, path.rfind(L'\\') + 1);
}

void AddItem(HMENU menu, Command command, const wchar_t *text, bool enabled = true, bool checked = false) {
	AppendMenuW(menu, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED) | (checked ? MF_CHECKED : MF_UNCHECKED), static_cast<UINT_PTR>(command), text);
}

void AddSeparator(HMENU menu) {
	AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
}

// 落とされたファイル。もう使えないよう、片付ける
std::vector<std::wstring> Dropped(HDROP drop) {
	std::vector<std::wstring> paths;
	for (UINT i = 0; i < DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i++) {
		std::wstring &path = paths.emplace_back(DragQueryFileW(drop, i, nullptr, 0), L'\0');
		DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size()) + 1);
	}
	DragFinish(drop);
	return paths;
}

// 窓に、ファイルを受け取れるかを尋ねる
UINT AcceptMessage() {
	static const UINT message = RegisterWindowMessageW(L"Chamemoleon.Accept");
	return message;
}

// 番号は、Settings::Shortcut
constexpr WORD ShortcutCommand(size_t shortcut) {
	return static_cast<WORD>(static_cast<size_t>(Command::Play) + shortcut);
}

HMENU EncodingMenu() {
	const HMENU menu = CreatePopupMenu();
	AddItem(menu, Command::ReopenUtf8, L"UTF-8");
	AddItem(menu, Command::ReopenUtf16, L"UTF-16");
	AddItem(menu, Command::ReopenShiftJis, L"Shift_JIS");
	return menu;
}

HMENU ThemeMenu(std::optional<bool> now) {
	const HMENU menu = CreatePopupMenu();
	AddItem(menu, Command::ThemeWindows, L"Windowsに合わせる", true, !now);
	AddItem(menu, Command::ThemeLight, L"ライト", true, now == false);
	AddItem(menu, Command::ThemeDark, L"ダーク", true, now == true);
	return menu;
}

// ファイルを選ぶ画面を出す。取りやめたら false
bool Choose(IFileDialog &dialog, HWND owner, const std::wstring &folder, const Candidates &candidates) {
	FILEOPENDIALOGOPTIONS options = 0;
	dialog.GetOptions(&options);
	dialog.SetOptions(options | FOS_DONTADDTORECENT | FOS_FORCEFILESYSTEM);
	ComPtr<IShellItem> item;
	if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(item.GetAddressOf())))) {
		dialog.SetFolder(item.Get());
	}
	const DialogCandidates inside(candidates);
	return SUCCEEDED(dialog.Show(owner));
}

std::wstring PathOf(IShellItem &item) {
	wchar_t *name = nullptr;
	if (FAILED(item.GetDisplayName(SIGDN_FILESYSPATH, &name))) {
		return {};
	}
	const std::wstring path = name;
	CoTaskMemFree(name);
	return path;
}

// 名前を付けて保存する画面に、一覧から選ぶ欄を足す。今のものが一覧になければ、それも足す
template <typename T, typename Name>
void AddList(IFileDialogCustomize &dialog, DWORD id, const wchar_t *label, std::vector<T> &items, const T &now, Name name) {
	auto selected = std::find(items.begin(), items.end(), now);
	if (selected == items.end()) {
		selected = items.insert(selected, now);
	}
	dialog.StartVisualGroup(id + 100, label);
	dialog.AddComboBox(id);
	for (DWORD i = 0; i < items.size(); i++) {
		dialog.AddControlItem(id, i, name(items[i]));
	}
	dialog.SetSelectedControlItem(id, static_cast<DWORD>(selected - items.begin()));
	dialog.EndVisualGroup();
}

}

MainWindow::MainWindow(HINSTANCE instance, CaptureGuard &captureGuard, std::wstring settingsFile, DWORD extended)
	: guard(captureGuard), hwnd(Create(instance, Procedure, extended)),
	candidates(hwnd, painter), sheet(hwnd, painter), panel(hwnd, painter), findBar(hwnd, painter), notice(hwnd, painter), curtain(hwnd, painter, true), tabBar(hwnd, painter), statusBar(hwnd, painter), scroller(hwnd, painter), finder(hwnd),
	file(std::move(settingsFile)), settings(file.empty() ? Settings() : Settings::Load(file)), saved(settings), font(FindFont(settings.font)), pinned(hwnd && Topmost(hwnd)) {
	if (!hwnd) {
		return;
	}
	documents.push_back(std::make_unique<Document>(hwnd));
	std::vector<ACCEL> table(std::begin(accelerators), std::end(accelerators));
	for (size_t i = 0; i < settings.keys.size(); i++) {
		const Key &key = settings.keys[i];
		table.push_back({ static_cast<BYTE>(FVIRTKEY | (key.control ? FCONTROL : 0) | (key.alt ? FALT : 0) | (key.shift ? FSHIFT : 0)), static_cast<WORD>(key.code), ShortcutCommand(i) });
	}
	keys = CreateAcceleratorTableW(table.data(), static_cast<int>(table.size()));
	if (!painter.Ready() || !candidates.Window() || !sheet.Window() || !findBar.Window() || !notice.Window() || !curtain.Window() || !panel.Window() || !tabBar.Window() || !statusBar.Window() || !scroller.Window() || !Current().Window() || !keys) {
		DestroyWindow(hwnd);
		hwnd = nullptr;
		return;
	}
	candidates.onGiveUp = [this] { notice.Show(L"この日本語入力では、変換の候補が相手に映ります"); };
	tabBar.onSelect = [this](size_t index) { Select(index); };
	tabBar.onClose = [this](size_t index) { CloseTab(index); };
	tabBar.onTip = [this](const std::wstring &text) { notice.Tip(text); };
	findBar.onTip = panel.onTip = tabBar.onTip;
	panel.onPress = [this](Panel::Button button) {
		switch (button) {
		case Panel::MenuButton:
			ShowMenu();
			break;
		case Panel::HideEye:
			Protect();
			break;
		case Panel::ShowEye:
			guard.SetHidden(false);
			Layout();
			break;
		case Panel::PinButton:
			Pin(!pinned);
			break;
		case Panel::PlayButton:
			Run(Command::Play);
			break;
		case Panel::TopButton:
			Run(Command::Top);
			break;
		default:
			break;
		}
	};
	panel.onTurn = [this](Panel::Dial dial, int value) { Turn(dial, value); };
	panel.SetKeys(Wide(KeyName(settings.keys[Settings::Play])), Wide(KeyName(settings.keys[Settings::Top])));
	scroller.onStop = [this] { ShowState(); };
	curtain.Show(L"この環境では、相手から見えないようにできません", { L"閉じる", L"見える状態で開く" }, [this](size_t button) {
		button == 0 ? CloseAll() : Uncover();
	});
	findBar.onChange = [this] { Search(); };
	findBar.onReplacementChange = [this] {
		replaced.reset();
		Forget();
	};
	findBar.onAction = [this](FindBar::Action action) {
		switch (action) {
		case FindBar::Action::Next:
		case FindBar::Action::Previous:
			FindNext(action == FindBar::Action::Next);
			break;
		case FindBar::Action::Replace:
		case FindBar::Action::ReplaceAll:
			Replace(action == FindBar::Action::ReplaceAll);
			break;
		case FindBar::Action::Close:
			CloseFind();
			break;
		}
	};
	finder.onCount = [this] { ShowCount(); };
	finder.Attach(&Current(), false);
	// 本文を隠している間は、本体がキー入力を受ける。変換を始めると、別の窓が出る
	ImmAssociateContext(hwnd, nullptr);
	guard.PrepareMain(hwnd);
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	settings.edit.window ? Put(hwnd, *settings.edit.window) : Center(hwnd);
	if (Cascade(hwnd)) {
		Remember();
		saved.edit.window = settings.edit.window;	// 動かさずに閉じたら、覚え直さない
	}
	if (UseColors(settings.dark)) {
		ApplyTheme();
	}
	ApplyView();
	Layout();
	Refresh();
}

MainWindow::~MainWindow() {
	if (hwnd) {
		DestroyWindow(hwnd);
	}
	if (keys) {
		DestroyAcceleratorTable(keys);
	}
}

void MainWindow::Show(int command) {
	if (!guard.Show(hwnd, command)) {
		Cover();
		guard.Show(hwnd, command);
	}
	Layout();
}

bool MainWindow::Translate(MSG &message) {
	if (!hwnd) {
		return false;
	}
	repeated = (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) && (message.lParam & (1 << 30));
	// Escは、手前のものから順に閉じる。変換中のものは、VK_PROCESSKEY で来るので、ここでは使わない
	const bool escape = message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE;
	if (escape && sheet.IsOpen()) {
		sheet.Cancel();		// 本文を押して、キー入力が面から離れていても閉じる
		return true;
	}
	if (panel.Translate(message) || findBar.Translate(message)) {
		return true;
	}
	// ホイールは、Windowsの設定によって、キー入力を受けている窓に届く。パネルの上なら、そちらへ回す
	if (message.message == WM_MOUSEWHEEL && WindowFromPoint(message.pt) == panel.Window()) {
		message.hwnd = panel.Window();
	}
	if (escape && findBar.IsOpen() && message.hwnd == Current().Window()) {
		CloseFind();
		return true;
	}
	// 流している間は、上下のキーで、本文だけを動かす。カーソルに任せると、始めた所へ戻ってしまう
	if (scroller.Running() && message.message == WM_KEYDOWN && message.hwnd == Current().Window() && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0) {
		const LPARAM page = Current().Send(SCI_LINESONSCREEN) - 1;
		const WPARAM key = message.wParam;
		if (const LPARAM rows = key == VK_UP ? -1 : key == VK_DOWN ? 1 : key == VK_PRIOR ? -page : key == VK_NEXT ? page : 0) {
			Current().Send(SCI_LINESCROLL, 0, rows);
			return true;
		}
	}
	// 置き換えた直後の「元に戻す」と「やり直し」は、入力欄にいても、本文に効かせる。置き換える前に書いた分は戻さない
	if (replaced && message.message == WM_KEYDOWN && (message.wParam == 'Z' || message.wParam == 'Y') && GetKeyState(VK_CONTROL) < 0 && findBar.Focused()
			&& (message.wParam == 'Y' || GetKeyState(VK_SHIFT) < 0 || Current().Send(SCI_GETUNDOCURRENT) > *replaced)) {
		message.hwnd = Current().Window();
	}
	return TranslateAcceleratorW(hwnd, keys, &message) != 0;
}

LRESULT CALLBACK MainWindow::Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	auto *const self = reinterpret_cast<MainWindow *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	return self ? self->Handle(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT MainWindow::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	if (const auto handled = guard.HandleMessage(hwnd, message, wParam, lParam)) {
		return *handled;
	}
	if (message == AcceptMessage()) {
		return Accepts();
	}
	if (message == CaptureGuard::FailedMessage()) {
		if (reinterpret_cast<HWND>(wParam) == hwnd && IsWindowVisible(hwnd) && guard.Hidden()) {		// 見せた後に届いたものは古い
			Cover();
		}
		return 0;
	}
	switch (message) {
	case WM_SIZE:
		if (wParam == SIZE_MINIMIZED) {
			scroller.Stop();
		}
		Layout();
		return 0;
	case WM_HOTKEY:
		repeated = false;
		if (IsWindowEnabled(hwnd)) {
			Run(static_cast<Command>(ShortcutCommand(wParam)));
		}
		return 0;
	case WM_DPICHANGED: {
		const RECT &area = *reinterpret_cast<const RECT *>(lParam);
		SetWindowPos(hwnd, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOZORDER | SWP_NOACTIVATE);
		Layout();		// 窓の大きさが同じでも、部品の高さは変わる
		return 0;
	}
	case WM_GETMINMAXINFO: {
		const SIZE size = OuterSize(hwnd, smallest);
		reinterpret_cast<MINMAXINFO *>(lParam)->ptMinTrackSize = { size.cx, size.cy };
		return 0;
	}
	case WM_ERASEBKGND:
		Erase(reinterpret_cast<HDC>(wParam));
		return 1;
	case WM_ACTIVATE:
		if (LOWORD(wParam) == WA_INACTIVE) {
			if (!sheet.IsOpen()) {
				resume = findBar.Focused() ? GetFocus() : nullptr;
			}
		} else if (covered) {
			Protect();		// また隠せるようになっていれば、本文を戻す
		} else {
			CheckFile();
		}
		break;
	case WM_SETTINGCHANGE:
		if (UseColors(settings.dark)) {
			ApplyTheme();
		}
		break;
	case WM_SYSCOLORCHANGE:
		ApplyTheme();
		return 0;
	case WM_DISPLAYCHANGE:
		if (covered) {
			Protect();
		}
		break;
	case WM_MOUSEACTIVATE:
		if (pinned) {
			SetForegroundWindow(hwnd);		// 本文かタイトルバーを押した。WS_EX_NOACTIVATE があると、押されただけでは手前に出ない
		}
		break;
	case WM_SETFOCUS:
		if (sheet.IsOpen()) {
			SetFocus(sheet.Window());
		} else if (!covered) {
			const HWND before = std::exchange(resume, nullptr);
			SetFocus(IsWindowVisible(before) ? before : Current().Window());
		}
		return 0;
	case WM_TIMER:
		if (wParam == Finder::timer) {
			finder.Tick();
		} else {
			KillTimer(hwnd, reasonTimer);
			if (findBar.IsOpen() && !covered) {
				notice.Warn(Wide(finder.Error()));
			}
		}
		return 0;
	case WM_NOTIFY:
		Notify(*reinterpret_cast<const SCNotification *>(lParam));
		return 0;
	case WM_COMMAND:
		if (IsWindowEnabled(hwnd)) {	// ファイルを選ぶ画面を出している間は、何もしない
			Run(static_cast<Command>(LOWORD(wParam)));
		}
		return 0;
	case checkedMessage:
		if (pending && pending == reinterpret_cast<const Checked *>(lParam)) {		// ほかのプロセスからも届く番号なので、そのまま使わない
			Compare(*std::unique_ptr<const Checked>(std::exchange(pending, nullptr)));
		}
		return 0;
	case WM_COPYDATA:
		return Receive(*reinterpret_cast<const COPYDATASTRUCT *>(lParam));
	case WM_DROPFILES:
		if (const std::vector<std::wstring> paths = Dropped(reinterpret_cast<HDROP>(wParam)); IsWindowEnabled(hwnd) && !covered) {
			Open(paths);
		}
		return 0;
	case WM_MOUSEWHEEL:
		if (const WORD held = GET_KEYSTATE_WPARAM(wParam); (held & MK_CONTROL) && !covered) {
			panel.Roll(held & MK_SHIFT ? Panel::Transparency : Panel::Size, GET_WHEEL_DELTA_WPARAM(wParam));
		}
		return 0;
	case WM_CONTEXTMENU:
		if (reinterpret_cast<HWND>(wParam) == Current().Window()) {
			ShowEditMenu({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
			return 0;
		}
		break;
	case WM_CLOSE:
		CloseAll();
		return 0;
	case WM_QUERYENDSESSION:
		if (std::none_of(documents.begin(), documents.end(), [](const auto &each) { return each->Modified(); })) {
			return TRUE;
		}
		ShutdownBlockReasonCreate(hwnd, unsaved);
		CloseAll();
		return FALSE;
	case WM_ENDSESSION:
		if (wParam) {
			SaveSettings();		// この後は、WM_DESTROY を待たずに終わる
		} else {
			ShutdownBlockReasonDestroy(hwnd);
		}
		return 0;
	case WM_DESTROY:
		SaveSettings();
		PostQuitMessage(0);
		return 0;
	case WM_NCDESTROY:
		return DefWindowProcW(std::exchange(hwnd, nullptr), message, wParam, lParam);
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

void MainWindow::Notify(const SCNotification &notification) {
	scroller.Notify(notification);
	for (const auto &each : documents) {
		if (each->Window() == notification.nmhdr.hwndFrom) {
			if (each->Notify(notification)) {
				Refresh();
			}
			break;
		}
	}
	finder.Notify(notification);
	if (replaced && notification.nmhdr.code == SCN_MODIFIED) {
		if (notification.modificationType & SC_PERFORMED_USER) {
			replaced.reset();
		} else if (notification.modificationType & SC_LASTSTEPINUNDOREDO) {
			notice.Dismiss();	// 「置き換えました」が、もう合わない
		}
	}
}

void MainWindow::Run(Command command) {
	sheet.Cancel();		// 面が覚えているタブが、なくならないうちに
	if (covered) {
		return;
	}
	Document &document = Current();
	switch (command) {
	case Command::New:
		if (Add()) {
			SetFocus(Current().Window());	// 帯にいても、すぐに書き始められるように
		}
		break;
	case Command::NewWindow:
		OpenWindow();
		break;
	case Command::Open:
		AskOpen();
		break;
	case Command::ClearRecent:
		Settings::ClearRecent(file);
		break;
	case Command::Save:
		Save(document);
		break;
	case Command::SaveAs:
		SaveAs(document);
		break;
	case Command::ReopenUtf8:
		Reopen(codec::Encoding::Utf8);
		break;
	case Command::ReopenUtf16:
		Reopen(codec::Encoding::Utf16Le);
		break;
	case Command::ReopenShiftJis:
		Reopen(codec::Encoding::ShiftJis);
		break;
	case Command::Exit:
		CloseAll();
		break;
	case Command::NextTab:
		Select((current + 1) % Count());
		break;
	case Command::PreviousTab:
		Select((current + Count() - 1) % Count());
		break;
	case Command::CloseTab:
		CloseTab(current);
		break;
	case Command::Undo:
		document.Send(SCI_UNDO);
		break;
	case Command::Cut:
		document.Send(SCI_CUT);
		break;
	case Command::Copy:
		document.Send(SCI_COPY);
		break;
	case Command::Paste:
		document.Send(SCI_PASTE);
		break;
	case Command::SelectAll:
		document.Send(SCI_SELECTALL);
		break;
	case Command::Find:
	case Command::Replace:
		OpenFind(command == Command::Replace);
		break;
	case Command::FindNext:
	case Command::FindPrevious:
		findBar.Remember();
		FindNext(command == Command::FindNext);
		break;
	case Command::GoToLine:
		AskLine();
		break;
	case Command::Wrap:
		settings.wrap = !settings.wrap;
		ApplyView();
		break;
	case Command::LineNumbers:
		settings.lineNumbers = !settings.lineNumbers;
		ApplyView();
		break;
	case Command::StatusBar:
		settings.statusBar = !settings.statusBar;
		Layout();
		Refresh();
		break;
	case Command::Symbols:
		settings.symbols = !settings.symbols;
		ApplyView();
		break;
	case Command::ResetSize:
		Turn(Panel::Size, 100);
		break;
	case Command::Font:
		AskFont();
		break;
	case Command::ThemeWindows:
	case Command::ThemeLight:
	case Command::ThemeDark:
		settings.dark = command == Command::ThemeWindows ? std::nullopt : std::optional(command == Command::ThemeDark);
		if (UseColors(settings.dark)) {
			ApplyTheme();
		}
		break;
	case Command::Pin:
		if (!repeated) {
			Pin(!pinned);
		}
		break;
	case Command::Play:
		Play();
		break;
	case Command::Slower:
	case Command::Faster:
		Turn(Panel::Speed, speedSlider.Fit(settings.speed + (command == Command::Faster ? speedStep : -speedStep)));
		break;
	case Command::PreviousHeading:
	case Command::NextHeading:
		GoToHeading(command == Command::NextHeading);
		break;
	case Command::Top:
		GoToTop(0);
		break;
	case Command::Minimize:
		Minimize();
		break;
	case Command::Look: {
		const CaptureGuard::Seen seen = CaptureGuard::Look(hwnd);
		notice.Show(seen == CaptureGuard::Seen::Shown ? L"映っています" : seen == CaptureGuard::Seen::Black ? L"黒い四角で映るおそれがあります" : L"映っていません");
		break;
	}
	case Command::Keys:
		ShowKeys();
		break;
	case Command::Menu:
		ShowMenu();
		break;
	case Command::About:
		ShowAbout();
		break;
	default:
		OpenRecent(static_cast<size_t>(command) - static_cast<size_t>(Command::Recent));
		break;
	}
}

bool MainWindow::Receive(const COPYDATASTRUCT &data) {
	if (data.dwData != filesMark || data.cbData > longestFiles || !Accepts()) {
		return false;
	}
	std::vector<std::wstring> paths;
	std::wstring_view rest(static_cast<const wchar_t *>(data.lpData), data.cbData / sizeof(wchar_t));
	while (!rest.empty()) {
		const size_t end = std::min(rest.find(L'\0'), rest.size());
		paths.emplace_back(rest.substr(0, end));
		rest.remove_prefix(std::min(end + 1, rest.size()));
	}
	ReplyMessage(TRUE);		// 開き終わるまで、渡した側を待たせない
	if (IsIconic(hwnd)) {
		ShowWindow(hwnd, SW_RESTORE);
	}
	SetForegroundWindow(hwnd);
	Open(paths);
	return true;
}

int MainWindow::PanelBottom() const {
	return covered ? 0 : Scale(hwnd, Panel::height);
}

int MainWindow::TabsBottom() const {
	return PanelBottom() + (Count() > 1 && !covered ? Scale(hwnd, TabBar::height) : 0);
}

int MainWindow::BarsBottom() const {
	return TabsBottom() + (covered ? 0 : Scale(hwnd, findBar.Height()));
}

RECT MainWindow::BodyArea() const {
	if (covered) {
		return {};
	}
	RECT client = {};
	GetClientRect(hwnd, &client);
	const int side = Scale(hwnd, border);
	return { side, BarsBottom() + Scale(hwnd, above), client.right - side, client.bottom - side - (StatusShown() ? Scale(hwnd, StatusBar::height) : 0) };
}

RECT MainWindow::MarkArea() const {
	const RECT body = BodyArea();
	return { body.left, body.top, body.left + Scale(hwnd, Scroller::width), body.bottom };
}

void MainWindow::Erase(HDC dc) const {
	RECT client = {};
	GetClientRect(hwnd, &client);
	const auto fill = [dc](const RECT &area, uint32_t color) {
		SetDCBrushColor(dc, Bgr(color));
		FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
	};
	fill(client, colors.body);
	if (!covered && !CaptureGuard::Actual(hwnd).value_or(false)) {
		// 相手から見える間は、本文の周りを色で囲む
		const RECT body = BodyArea();
		fill({ 0, BarsBottom(), client.right, body.bottom + body.left }, colors.visible);
		fill({ body.left, BarsBottom(), body.right, body.bottom }, colors.body);
	}
}

void MainWindow::Layout() {
	if (IsIconic(hwnd)) {
		return;
	}
	RECT client = {};
	GetClientRect(hwnd, &client);
	panel.SetArea(covered ? RECT{} : client);
	tabBar.Place({ 0, PanelBottom(), client.right, TabsBottom() });
	findBar.SetArea(covered ? RECT{} : RECT{ 0, TabsBottom(), client.right, client.bottom });
	Current().Place(BodyArea());
	scroller.SetArea(MarkArea());
	statusBar.Place(StatusShown() ? RECT{ 0, client.bottom - Scale(hwnd, StatusBar::height), client.right, client.bottom } : RECT{});
	sheet.SetArea({ 0, PanelBottom(), client.right, client.bottom });
	notice.SetArea({ 0, BarsBottom(), client.right, client.bottom });
	curtain.SetArea(covered ? client : RECT{});
	if (ShowState() || !CaptureGuard::Actual(hwnd).value_or(false)) {
		InvalidateRect(hwnd, nullptr, TRUE);	// 見える間の枠は、大きさが変わるたびに描き直す
	}
}

bool MainWindow::ShowState() {
	return panel.Set({ CaptureGuard::Actual(hwnd).value_or(false), pinned, scroller.Running(), { settings.speed, Mode().size, Mode().transparency } });
}

void MainWindow::ApplyTheme() {
	const BOOL frame = dark;
	DwmSetWindowAttribute(hwnd, darkFrame, &frame, sizeof frame);
	// Windows 10では、窓が手前に出るか隠れるまで、タイトルバーの色が変わらない
	const bool active = GetForegroundWindow() == hwnd;
	SendMessageW(hwnd, WM_NCACTIVATE, !active, 0);
	SendMessageW(hwnd, WM_NCACTIVATE, active, 0);
	EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL {
		SendMessageW(child, WM_SYSCOLORCHANGE, 0, 0);
		return TRUE;
	}, 0);
	RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void MainWindow::ApplyView() {
	Current().SetView({ Mode().size, settings.wrap, settings.lineNumbers, settings.symbols, pinned, font });
	scroller.SetSpeed(settings.speed);
	scroller.SetArea(MarkArea());
	SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(255 - 255 * Mode().transparency / 100), LWA_ALPHA);
	ShowState();
}

void MainWindow::Turn(Panel::Dial dial, int value) {
	(dial == Panel::Speed ? settings.speed : dial == Panel::Size ? Mode().size : Mode().transparency) = value;
	ApplyView();
}

void MainWindow::Pin(bool on) {
	Remember();
	// 手前にないと、成功と返っても、効かないことがある
	for (int i = 0; i < 2 && Topmost(hwnd) != on; i++) {
		SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	}
	if (Topmost(hwnd) != on) {
		return;
	}
	pinned = on;
	// 部品を押しても、使っているアプリが入力を受け続けるように。部品が MA_NOACTIVATE を返すだけでは、押した時点で、どの窓にも届かなくなる
	const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	SetWindowLongPtrW(hwnd, GWL_EXSTYLE, on ? style | WS_EX_NOACTIVATE : style & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
	Listen(on);
	Settings::Mode &mode = Mode();
	if (!mode.window) {
		// 初めてなら、何も変えない。最大化していたときだけ、画面の右に寄せる
		mode = settings.edit;
		if (IsZoomed(hwnd)) {
			const RECT work = WorkArea(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
			mode.window = { work.right - OuterSize(hwnd, beside).cx, work.top + Scale(hwnd, 80), beside.cx, beside.cy };
		}
	}
	if (IsZoomed(hwnd)) {
		ShowWindow(hwnd, SW_SHOWNOACTIVATE);
	}
	Put(hwnd, *mode.window);
	if (maximized[on]) {
		ShowWindow(hwnd, SW_MAXIMIZE);
	}
	ApplyView();
	Layout();
	Refresh();
	if (!covered && !guard.Verify(hwnd)) {
		Cover();
	}
	SaveSettings();
}

void MainWindow::Listen(bool on) {
	for (size_t i = 0; i < settings.keys.size(); i++) {
		const int id = static_cast<int>(i);
		UnregisterHotKey(hwnd, id);
		const Key &key = settings.keys[i];
		const UINT once = i == Settings::Play || i == Settings::Minimize ? MOD_NOREPEAT : 0;
		heard[i] = on && RegisterHotKey(hwnd, id, (key.control ? MOD_CONTROL : 0u) | (key.alt ? MOD_ALT : 0u) | (key.shift ? MOD_SHIFT : 0u) | once, static_cast<UINT>(key.code));
	}
}

void MainWindow::Play() {
	if (repeated || IsIconic(hwnd)) {
		return;
	}
	if (const int line = scroller.Line(); scroller.Running()) {
		scroller.Stop();
		Current().BringCaret(line);		// 続けて押した矢印や、打った文字で、始めた所へ戻らないように
	} else {
		scroller.Start(Current());
		ShowState();
	}
}

void MainWindow::GoToTop(int line) {
	if (scroller.Running()) {
		scroller.Jump(line);
	} else {
		scroller.Forget();
		Current().SetTop(static_cast<size_t>(Current().Send(SCI_POSITIONFROMLINE, static_cast<WPARAM>(line))), 0);
	}
}

void MainWindow::Minimize() {
	EndMenu();
	const HWND before = GetForegroundWindow();
	if (!IsIconic(hwnd)) {
		ShowWindow(hwnd, before == hwnd ? SW_MINIMIZE : SW_SHOWMINNOACTIVE);
		return;
	}
	WINDOWPLACEMENT placement = {};
	placement.length = sizeof placement;
	GetWindowPlacement(hwnd, &placement);
	if (placement.flags & WPF_RESTORETOMAXIMIZED) {
		ShowWindow(hwnd, SW_RESTORE);		// 手前に出ずに、最大化へ戻す方法はない
		SetForegroundWindow(before);
	} else {
		ShowWindow(hwnd, SW_SHOWNOACTIVATE);
	}
}

void MainWindow::GoToHeading(bool forward) {
	const Document &document = Current();
	const int reading = scroller.Line();
	const int from = reading >= 0 ? reading : static_cast<int>(document.Send(SCI_DOCLINEFROMVISIBLE, static_cast<WPARAM>(document.Send(SCI_GETFIRSTVISIBLELINE))));
	if (const int heading = document.FindHeading(from, forward); heading >= 0) {
		document.Send(SCI_SETENDATLASTLINE, FALSE);		// 終わりのほうの見出しも、上端まで上げられるように
		GoToTop(heading);
	} else if (document.FindHeading(-1, true) < 0) {
		document.Send(SCI_LINESCROLL, 0, forward ? 3 : -3);
	} else if (!forward) {
		GoToTop(0);
	}
}

void MainWindow::ShowKeys() {
	if (!pinned) {
		Listen(true);		// 使えるかを調べる
	}
	std::wstring text = L"最前面の間は、ほかのアプリを使っていても効くキー\n";
	for (size_t i = 0; i < settings.keys.size(); i++) {
		text += Wide(KeyName(settings.keys[i])) + L"\t" + shortcutNames[i] + (heard[i] ? L"\n" : L"（ほかのアプリが使用中）\n");
	}
	if (!pinned) {
		Listen(false);
	}
	OpenSheet({ .text = text + otherKeys, .buttons = { L"閉じる" }, .enter = 0 }, {});
}

void MainWindow::Remember() {
	WINDOWPLACEMENT placement = {};
	placement.length = sizeof placement;
	GetWindowPlacement(hwnd, &placement);
	RECT outer = placement.rcNormalPosition;
	maximized[pinned] = IsZoomed(hwnd) || (IsIconic(hwnd) && (placement.flags & WPF_RESTORETOMAXIMIZED));
	if (!IsZoomed(hwnd) && !IsIconic(hwnd)) {
		GetWindowRect(hwnd, &outer);
	}
	const SIZE frame = OuterSize(hwnd, {});
	Mode().window = { outer.left, outer.top, std::lround(Unscale(hwnd, outer.right - outer.left - frame.cx)), std::lround(Unscale(hwnd, outer.bottom - outer.top - frame.cy)) };
}

void MainWindow::SaveSettings() {
	if (!file.empty()) {
		Remember();
		if (settings.Save(file, saved)) {
			saved = settings;
		}
	}
}

void MainWindow::AskFont() {
	LOGFONTW chosen = {};
	chosen.lfHeight = -MulDiv(11 * Mode().size, static_cast<int>(GetDpiForWindow(hwnd)), 7200);
	chosen.lfCharSet = DEFAULT_CHARSET;
	lstrcpynW(chosen.lfFaceName, Wide(settings.font.empty() ? font.family : settings.font).c_str(), LF_FACESIZE);
	CHOOSEFONTW dialog = {};
	dialog.lStructSize = sizeof dialog;
	dialog.hwndOwner = hwnd;
	dialog.lpLogFont = &chosen;
	dialog.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_FORCEFONTEXIST | CF_NOVERTFONTS | CF_NOSCRIPTSEL;
	// 起動を遅くしないよう、使うときに読み込む
	const HMODULE library = LoadLibraryExW(L"comdlg32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	const auto choose = library ? reinterpret_cast<decltype(&ChooseFontW)>(reinterpret_cast<void *>(GetProcAddress(library, "ChooseFontW"))) : nullptr;
	const DialogCandidates inside(candidates);
	if (choose && choose(&dialog)) {
		settings.font = Utf8(chosen.lfFaceName);
		font = FindFont(settings.font);
		Turn(Panel::Size, sizeSlider.Fit(dialog.iPointSize / 11.0 * 10));
	}
}

void MainWindow::Refresh() {
	std::vector<TabBar::Tab> tabs;
	for (const auto &each : documents) {
		tabs.push_back({ each->Name(), each->Path().empty() ? each->Name() : each->Path(), each->Modified() });
	}
	tabBar.Set(std::move(tabs), current);
	if (!StatusShown()) {
		return;
	}
	const Document &document = Current();
	std::vector<std::wstring> items = {
		std::to_wstring(document.Line()) + L":" + std::to_wstring(document.Column()),
		codec::EncodingName(document.Format()), codec::EolName(document.Format().eol),
	};
	if (document.Overtype()) {
		items.push_back(L"上書き");
	}
	statusBar.Set(Count() > 1 ? std::wstring() : document.Name() + (document.Modified() ? L" *" : L""), std::move(items));
}

void MainWindow::Protect() {
	guard.SetHidden(true);
	guard.Verify(hwnd) ? Uncover() : Cover();
}

void MainWindow::Cover() {
	if (!std::exchange(covered, true)) {
		scroller.Stop();
		sheet.Cancel();
		notice.Warn({});
		notice.Hide();
		// ファイル名の並ぶメニューと、ファイルを選ぶ画面は、隠したまま閉じる
		EndMenu();
		if (const HWND popup = GetLastActivePopup(hwnd); popup != hwnd) {
			PostMessageW(popup, WM_COMMAND, IDCANCEL, 0);
		}
	}
	if (IsIconic(hwnd)) {
		return;		// 消した姿を描けない。戻ったときに、もう一度ここへ来る
	}
	Layout();
	RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);		// 消した跡を残さない
	guard.Expose(hwnd);		// 隠したままだと、本人の画面からも消えることがある
}

void MainWindow::Uncover() {
	const bool before = std::exchange(covered, false);
	Layout();
	if (before) {
		InvalidateRect(hwnd, nullptr, TRUE);
		ShowCount();
		if (GetFocus() == hwnd) {
			SetFocus(Current().Window());
		}
	}
}

void MainWindow::OpenSheet(Sheet::Content content, Sheet::Done done) {
	sheet.Cancel();
	Raise();
	resume = findBar.Focused() ? GetFocus() : nullptr;
	sheet.Open(std::move(content), [this, done = std::move(done)](int button, const std::wstring &number) {
		resume = nullptr;
		if (done) {
			done(button, number);
		}
		GiveBack();
	});
}

void MainWindow::Raise() {
	if (!front) {
		front.emplace(hwnd);
	}
}

void MainWindow::GiveBack() {
	if (!sheet.IsOpen()) {
		front.reset();
	}
}

void MainWindow::ShowMenu() {
	const Document &document = Current();
	const HMENU menu = CreatePopupMenu();
	AddItem(menu, Command::New, L"新規\tCtrl+N");
	AddItem(menu, Command::Open, L"開く…\tCtrl+O");
	recent = file.empty() ? std::vector<std::wstring>() : Settings::Recent(file);
	const HMENU files = CreatePopupMenu();
	for (size_t i = 0; i < recent.size(); i++) {
		AppendMenuW(files, MF_STRING, static_cast<UINT_PTR>(Command::Recent) + i, painter.MenuName(recent[i]).c_str());
	}
	AddSeparator(files);
	AddItem(files, Command::ClearRecent, L"一覧を消す");
	AppendMenuW(menu, MF_POPUP | (recent.empty() ? MF_GRAYED : MF_ENABLED), reinterpret_cast<UINT_PTR>(files), L"最近使ったファイル");
	AddItem(menu, Command::Save, L"保存\tCtrl+S", document.Exact());
	AddItem(menu, Command::SaveAs, L"名前を付けて保存…\tCtrl+Shift+S", document.Exact());
	AppendMenuW(menu, MF_POPUP | (document.Path().empty() ? MF_GRAYED : MF_ENABLED), reinterpret_cast<UINT_PTR>(EncodingMenu()), L"文字コードを選んで開き直す");
	AddSeparator(menu);
	AddItem(menu, Command::Find, L"検索\tCtrl+F");
	AddItem(menu, Command::Replace, L"置換\tCtrl+R");
	AddItem(menu, Command::GoToLine, L"行へ移動…\tCtrl+J");
	AddSeparator(menu);
	AddItem(menu, Command::Wrap, L"折り返し", true, settings.wrap);
	AddItem(menu, Command::LineNumbers, L"行番号", !pinned, settings.lineNumbers);
	AddItem(menu, Command::StatusBar, L"ステータスバー", !pinned, settings.statusBar);
	AddItem(menu, Command::Symbols, L"空白と改行の記号", true, settings.symbols);
	AddItem(menu, Command::Font, L"フォント…");
	AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(ThemeMenu(settings.dark)), L"テーマ");
	AddSeparator(menu);
	AddItem(menu, Command::NewWindow, L"新しいウィンドウ\tCtrl+Shift+N");
	AddItem(menu, Command::Look, L"映らないか確かめる");
	AddItem(menu, Command::Keys, L"キー操作の一覧");
	AddItem(menu, Command::About, L"Chamemoleonについて");
	AddItem(menu, Command::Exit, L"終了");
	POINT below = { Scale(hwnd, static_cast<int>(PanelLayout::side)), Scale(hwnd, static_cast<int>(PanelLayout::side + PanelLayout::row)) };
	ClientToScreen(hwnd, &below);
	Track(menu, below);
}

void MainWindow::ShowEditMenu(POINT screen) {
	const Document &document = Current();
	if (screen.x == -1 && screen.y == -1) {
		// キーボードから開いた。カーソルのすぐ下に出す。画面の外なら、本文の端に寄せる
		const LRESULT position = document.Send(SCI_GETCURRENTPOS);
		RECT body = {};
		GetClientRect(document.Window(), &body);
		const LONG below = static_cast<LONG>(document.Send(SCI_POINTYFROMPOSITION, 0, position) + document.Send(SCI_TEXTHEIGHT));
		screen.x = std::clamp<LONG>(static_cast<LONG>(document.Send(SCI_POINTXFROMPOSITION, 0, position)), 0, body.right);
		screen.y = std::clamp<LONG>(below, 0, body.bottom);
		ClientToScreen(document.Window(), &screen);
	}
	const bool writable = !document.Send(SCI_GETREADONLY);
	const bool selected = !document.Send(SCI_GETSELECTIONEMPTY);
	const HMENU menu = CreatePopupMenu();
	AddItem(menu, Command::Undo, L"元に戻す\tCtrl+Z", document.Send(SCI_CANUNDO) != 0);
	AddItem(menu, Command::Cut, L"切り取り\tCtrl+X", writable && selected);
	AddItem(menu, Command::Copy, L"コピー\tCtrl+C", selected);
	AddItem(menu, Command::Paste, L"貼り付け\tCtrl+V", document.Send(SCI_CANPASTE) != 0);
	AddItem(menu, Command::SelectAll, L"すべて選択\tCtrl+A");
	Track(menu, screen);
}

void MainWindow::Track(HMENU menu, POINT screen) {
	Raise();
	const int chosen = TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, screen.x, screen.y, hwnd, nullptr);
	DestroyMenu(menu);
	if (chosen) {
		Run(static_cast<Command>(chosen));
	}
	GiveBack();
}

size_t MainWindow::Index(const Document &document) const {
	const auto found = std::find_if(documents.begin(), documents.end(), [&](const auto &each) { return each.get() == &document; });
	return static_cast<size_t>(found - documents.begin());
}

bool MainWindow::Add() {
	auto document = std::make_unique<Document>(hwnd);
	if (!document->Window()) {
		return false;
	}
	documents.push_back(std::move(document));
	Select(Count() - 1);
	Layout();		// タブの段が出ることがある
	return true;
}

void MainWindow::Select(size_t index) {
	if (index == current) {
		return;
	}
	// 面とお知らせは、今のタブを覚えていることがある
	sheet.Cancel();
	notice.Hide();
	scroller.Forget();
	Document &before = Current();
	current = index;
	ApplyView();
	Current().Place(BodyArea());
	finder.Attach(&Current(), findBar.IsOpen());
	replaced.reset();
	if (GetActiveWindow() == hwnd && !findBar.Focused()) {
		SetFocus(hwnd);		// 今の本文へ渡る
	}
	before.Place({});
	Refresh();
	CheckFile();
	if (!Current().Exact()) {
		TellReadOnly();		// 打っても何も起こらない理由が分かるように
	}
}

void MainWindow::Remove(size_t index) {
	sheet.Cancel();
	if (Count() == 1 && !Add()) {
		return;
	}
	if (index == current) {
		Select(index + 1 < Count() ? index + 1 : index - 1);
	}
	const auto removed = std::move(documents[index]);	// 一覧から外してから消す。消える間にも知らせが届く
	documents.erase(documents.begin() + static_cast<std::ptrdiff_t>(index));
	if (index < current) {
		current--;
	}
	Layout();
	Refresh();
}

void MainWindow::CloseTab(size_t index) {
	Document *const document = documents[index].get();
	ConfirmClose({ document }, [this, document] { Remove(Index(*document)); });
}

void MainWindow::CloseAll() {
	if (!IsWindowEnabled(hwnd)) {
		return;		// ファイルを選ぶ画面を出している
	}
	std::vector<Document *> all;
	for (const auto &each : documents) {
		all.push_back(each.get());
	}
	ConfirmClose(std::move(all), [this] { DestroyWindow(hwnd); });
}

void MainWindow::ConfirmClose(std::vector<Document *> closing, std::function<void()> close) {
	std::vector<Document *> asked = closing;
	std::erase_if(asked, [](const Document *each) { return !each->Modified(); });
	if (asked.empty()) {
		sheet.Cancel();
		close();
		return;
	}
	if (IsIconic(hwnd)) {
		ShowWindow(hwnd, SW_RESTORE);	// 最小化したままだと、確認が見えない
	}
	Sheet::Content content = { .text = unsaved, .buttons = { L"保存して閉じる", L"保存せずに閉じる", quit }, .enter = 0 };
	if (!covered) {
		for (size_t i = 0; i < std::min(asked.size(), shownNames); i++) {
			content.names.push_back(asked[i]->Name());
		}
		if (asked.size() > shownNames) {
			content.names.push_back(L"ほか" + std::to_wstring(asked.size() - shownNames) + L"件");
		}
	}
	OpenSheet(std::move(content), [this, closing = std::move(closing), asked = std::move(asked), close = std::move(close)](int button, const std::wstring &) {
		if (button == 0) {
			for (Document *const each : asked) {
				if (!Save(*each)) {
					return;
				}
			}
		} else if (button != 1) {
			return;
		}
		// 確認を出している間も本文に書ける。後から未保存になったものがあれば、確かめ直す
		if (std::any_of(closing.begin(), closing.end(), [&](Document *each) { return each->Modified() && std::find(asked.begin(), asked.end(), each) == asked.end(); })) {
			ConfirmClose(closing, close);
		} else {
			close();
		}
	});
}

void MainWindow::AskOpen() {
	ComPtr<IFileOpenDialog> dialog;
	const HRESULT created = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf()));
	if (FAILED(created)) {
		notice.Show(L"開けませんでした。" + Reason(static_cast<DWORD>(created)));
		return;
	}
	dialog->SetOptions(FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
	ComPtr<IShellItemArray> items;
	if (!Choose(*dialog.Get(), hwnd, FolderOf(Current().Path()), candidates) || FAILED(dialog->GetResults(&items))) {
		return;
	}
	DWORD count = 0;
	items->GetCount(&count);
	std::vector<std::wstring> paths;
	for (DWORD i = 0; i < count; i++) {
		ComPtr<IShellItem> item;
		if (SUCCEEDED(items->GetItemAt(i, &item))) {
			paths.push_back(PathOf(*item.Get()));
		}
	}
	Open(paths);
}

void MainWindow::Open(const std::vector<std::wstring> &paths) {
	sheet.Cancel();
	notice.Hide();
	std::vector<std::wstring> failed;
	DWORD reason = ERROR_SUCCESS;	// 最初に失敗したもの
	for (const std::wstring &each : paths) {
		const std::wstring path = FullPath(each);
		if (const DWORD error = path.empty() ? ERROR_SUCCESS : OpenFile(path)) {
			reason = failed.empty() ? error : reason;
			failed.push_back(path.substr(path.rfind(L'\\', path.size() - 2) + 1));	// 末尾の \ は、区切りとみなさない
		}
	}
	// 途中で知らせると、次に開いたもので消える
	if (!failed.empty()) {
		const std::wstring rest = failed.size() > 1 ? L"ほか" + std::to_wstring(failed.size() - 1) + L"件" : L"";
		notice.Show(failed[0] + rest + L"を開けませんでした。" + Reason(reason));
	} else if (!Current().Exact()) {
		TellReadOnly();
	}
}

void MainWindow::OpenRecent(size_t index) {
	if (index >= recent.size()) {
		return;
	}
	const std::wstring path = recent[index];
	DWORD error = ERROR_SUCCESS;
	if (const File found(path, 0, shareAll, OPEN_EXISTING); !found) {
		error = GetLastError();
	}
	if (error) {
		notice.Show(path.substr(path.rfind(L'\\') + 1) + L"を開けませんでした。" + Reason(error));		// 空の新規にはしない
	} else {
		Open({ path });
	}
}

void MainWindow::OpenWindow() {
	const std::wstring program = ProgramPath();
	std::wstring line = L"\"" + program + L"\" /new";
	STARTUPINFOW start = {};
	start.cb = sizeof start;
	PROCESS_INFORMATION process = {};
	if (CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &process)) {
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
	} else {
		notice.Show(L"新しいウィンドウを出せませんでした。" + Reason(GetLastError()));
	}
}

bool MainWindow::HandOver(const std::vector<std::wstring> &paths) {
	std::wstring list;
	for (const std::wstring &each : paths) {
		list += FullPath(each) + L'\0';
	}
	COPYDATASTRUCT data = { filesMark, static_cast<DWORD>(list.size() * sizeof(wchar_t)), list.data() };
	// 手前の窓から順に尋ねる
	return !EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
		wchar_t name[32] = {};
		DWORD_PTR answer = FALSE;
		if (!GetClassNameW(window, name, static_cast<int>(std::size(name))) || std::wstring_view(name) != appName
			|| !SendMessageTimeoutW(window, AcceptMessage(), 0, 0, SMTO_ABORTIFHUNG, 1000, &answer) || !answer) {
			return TRUE;
		}
		DWORD process = 0;
		GetWindowThreadProcessId(window, &process);
		AllowSetForegroundWindow(process);
		return !SendMessageTimeoutW(window, WM_COPYDATA, 0, parameter, SMTO_ABORTIFHUNG, 5000, &answer) || !answer;
	}, reinterpret_cast<LPARAM>(&data));
}

DWORD MainWindow::OpenFile(const std::wstring &path) {
	const std::wstring real = Document::RealPath(path);
	for (size_t i = 0; i < Count(); i++) {
		if (documents[i]->IsFile(path, real)) {
			Select(i);
			return ERROR_SUCCESS;
		}
	}
	const size_t before = current;
	const bool added = Count() > 1 || !Current().Blank();
	if (added && !Add()) {
		return ERROR_NOT_ENOUGH_MEMORY;
	}
	scroller.Forget();
	const DWORD error = Current().Open(path);
	if (error == ERROR_FILE_NOT_FOUND) {
		Current().SetPath(path);
	} else if (error) {
		if (added) {
			const size_t failed = current;
			Select(before);
			Remove(failed);
		}
		return error;
	} else if (!file.empty()) {
		Settings::AddRecent(file, path);
	}
	Refresh();
	return ERROR_SUCCESS;
}

bool MainWindow::Save(Document &document) {
	return document.Path().empty() ? SaveAs(document) : SaveTo(document, document.Path(), document.Format());
}

bool MainWindow::SaveAs(Document &document) {
	sheet.Cancel();
	if (covered) {		// 隠せないので、ファイルを選ぶ画面に並ぶフォルダーの中の名前が、相手に映る
		notice.Show(L"相手から見えないようにできないため、名前を付けて保存できません");
		return false;
	}
	Select(Index(document));	// どれを保存するのか、見えるようにする
	if (!document.Exact()) {
		TellReadOnly();
		return false;
	}
	ComPtr<IFileSaveDialog> dialog;
	ComPtr<IFileDialogCustomize> lists;
	HRESULT created = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf()));
	if (SUCCEEDED(created)) {
		created = dialog.As(&lists);
	}
	if (FAILED(created)) {
		notice.Show(L"保存できませんでした。" + Reason(static_cast<DWORD>(created)));
		return false;
	}
	constexpr COMDLG_FILTERSPEC types[] = { { L"テキスト", L"*.txt" }, { L"すべてのファイル", L"*.*" } };
	if (document.Path().empty()) {
		dialog->SetFileTypes(2, types);
		dialog->SetDefaultExtension(L"txt");
	} else {
		dialog->SetFileTypes(1, types + 1);
	}
	dialog->SetFileName(document.Name().c_str());

	using codec::Encoding;
	constexpr DWORD encodingList = 1;
	constexpr DWORD eolList = 2;
	codec::Format format = document.Format();
	std::vector<codec::Format> formats = {
		{ Encoding::Utf8, false, format.eol }, { Encoding::Utf8, true, format.eol }, { Encoding::Utf16Le, true, format.eol }, { Encoding::ShiftJis, false, format.eol },
	};
	std::vector<codec::Eol> eols = { codec::Eol::CrLf, codec::Eol::Lf };
	AddList(*lists.Get(), encodingList, L"文字コード", formats, format, codec::EncodingName);
	AddList(*lists.Get(), eolList, L"改行コード", eols, format.eol, codec::EolName);

	ComPtr<IShellItem> item;
	if (!Choose(*dialog.Get(), hwnd, FolderOf(document.Path()), candidates) || FAILED(dialog->GetResult(&item))) {
		return false;
	}
	const std::wstring path = PathOf(*item.Get());
	DWORD chosen = 0;
	if (SUCCEEDED(lists->GetSelectedControlItem(encodingList, &chosen)) && chosen < formats.size()) {
		format = formats[chosen];
	}
	if (SUCCEEDED(lists->GetSelectedControlItem(eolList, &chosen)) && chosen < eols.size()) {
		format.eol = eols[chosen];
	}
	const std::wstring real = Document::RealPath(path);
	for (const auto &each : documents) {
		if (each.get() != &document && each->IsFile(path, real)) {
			notice.Show(L"ほかのタブで開いているため、保存できません");
			return false;
		}
	}
	return SaveTo(document, path, format);
}

bool MainWindow::SaveTo(Document &document, const std::wstring &path, const codec::Format &format) {
	sheet.Cancel();
	// 最後に読み書きした後で、ほかのソフトが直していたら、黙って消さない。なくなっていれば、作り直す
	if (const Stamp now = path == document.Path() ? StampOf(path).value_or(Stamp()) : Stamp(); now != Stamp() && now != document.Seen()) {
		Select(Index(document));
		AskChanged([this, &document, path, format, now] {
			document.SetSeen(now);
			SaveTo(document, path, format);
		});
		return false;
	}
	const Document::Saved result = document.Save(path, format);
	if (result.Ok()) {
		if (!file.empty()) {
			Settings::AddRecent(file, path);
		}
		notice.Hide();
		Refresh();
		return true;
	}
	Select(Index(document));	// お知らせのボタンは、今のタブに効く
	if (!document.Exact()) {
		TellReadOnly();
	} else if (result.missing > 0) {
		notice.Show(codec::EncodingName(format) + (L"で表せない文字が" + std::to_wstring(result.missing)) + L"か所あります", { L"最初の場所へ", L"UTF-8で保存" },
			[this, &document, path, format](size_t button) {
				if (button == 1) {
					SaveTo(document, path, { codec::Encoding::Utf8, false, format.eol });
					return;
				}
				// お知らせが出ている間に書き換えられるので、探し直す
				const char *const body = reinterpret_cast<const char *>(document.Send(SCI_GETCHARACTERPOINTER));
				const std::string_view text(body, body ? static_cast<size_t>(document.Send(SCI_GETLENGTH)) : 0);	// メモリーが足りないと空
				if (const codec::Encoded encoded = codec::Encode(text, format, windowsCp932); encoded.missing > 0) {
					document.GoTo(encoded.first);
				}
			});
	} else {
		// 控えの場所には、フォルダーの名前が入る。隠せない間は出さない
		notice.Show(L"保存できませんでした。" + Reason(result.error) + (result.backup.empty() || covered ? L"" : L"元の内容は" + result.backup + L"にあります"),
			{ L"名前を付けて保存" }, [this, &document](size_t) { SaveAs(document); });
	}
	return false;
}

void MainWindow::Reopen(codec::Encoding encoding) {
	if (Current().Path().empty()) {
		return;
	}
	const auto reopen = [this, encoding] {
		notice.Hide();
		scroller.Forget();
		if (const DWORD error = Current().Open(Current().Path(), encoding)) {
			notice.Show(L"開けませんでした。" + Reason(error));
		} else {
			finder.Attach(&Current(), findBar.IsOpen());	// 選択範囲を外す。前の中身のもの
			if (!Current().Exact()) {
				TellReadOnly();
			}
		}
		Refresh();
	};
	if (!Current().Modified()) {
		reopen();
		return;
	}
	OpenSheet({ .text = unsaved, .buttons = { L"保存せずに開き直す", quit } }, [reopen](int button, const std::wstring &) {
		if (button == 0) {
			reopen();
		}
	});
}

void MainWindow::CheckFile() {
	if (pending || scroller.Running() || Current().Path().empty()) {		// 読んでいる間は、中身を替えない
		return;
	}
	pending = new Checked{ hwnd, Current().Path(), Current().Seen() };
	if (!TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void *context) {
		auto *const result = static_cast<Checked *>(context);
		result->stamp = StampOf(result->path);
		if (!PostMessageW(result->window, checkedMessage, 0, reinterpret_cast<LPARAM>(result))) {
			delete result;		// 窓が、もうない
		}
	}, pending, nullptr)) {
		delete std::exchange(pending, nullptr);
	}
}

void MainWindow::Compare(const Checked &now) {
	Document &document = Current();
	if (document.Path() != now.path || document.Seen() != now.seen) {
		CheckFile();		// 待っている間に、タブが替わったか、自分で保存した
		return;
	}
	// 面に答えている間に、中身を変えない。次に手前に来たときに、また調べる
	if (!now.stamp || covered || sheet.IsOpen() || !IsWindowEnabled(hwnd)) {
		return;
	}
	const bool lost = *now.stamp == Stamp() && document.Seen() != Stamp();		// 初めからないものは、まだ保存していないだけ
	if (lost && !document.Lost()) {
		notice.Show(L"元のファイルがありません。保存すると作り直します");
	}
	document.SetLost(lost);
	if (lost || *now.stamp == document.Seen()) {
		return;
	}
	if (document.Modified()) {
		AskChanged([&document, stamp = *now.stamp] { document.SetSeen(stamp); });
	} else if (Reload()) {
		notice.Show(L"ほかのソフトの変更を読み込みました");
	}
}

void MainWindow::AskChanged(std::function<void()> keep) {
	notice.Show(L"ほかのソフトで変更されました", { L"読み直す", L"このまま" }, [this, keep = std::move(keep)](size_t button) { button == 0 ? static_cast<void>(Reload()) : keep(); });
}

bool MainWindow::Reload() {
	Document &document = Current();
	const LRESULT top = document.Send(SCI_DOCLINEFROMVISIBLE, static_cast<WPARAM>(document.Send(SCI_GETFIRSTVISIBLELINE)));
	const int line = document.Line();
	scroller.Forget();
	const codec::Encoding before = document.Format().encoding;
	DWORD error = document.Open(document.Path());
	// 判別できないか、英数字だけで決め手がなければ、前の文字コードで開き直す
	if (!error && (!document.Exact() || (before == codec::Encoding::ShiftJis && document.Plain()))) {
		error = document.Open(document.Path(), before);
	}
	if (error) {
		notice.Show(L"開けませんでした。" + Reason(error));
	} else {
		finder.Attach(&document, findBar.IsOpen());
		document.GoToLine(line);
		document.SetTop(static_cast<size_t>(document.Send(SCI_POSITIONFROMLINE, static_cast<WPARAM>(std::min(top, document.Send(SCI_GETLINECOUNT) - 1)))), 0);
	}
	Refresh();
	if (!error && !document.Exact()) {
		TellReadOnly();
	}
	return !error && document.Exact();
}

void MainWindow::TellReadOnly() {
	notice.Show(L"文字コードを判別できないため、読み取り専用で開きました", { L"文字コードを選ぶ" }, [this](size_t) {
		POINT corner = { 0, BarsBottom() };
		ClientToScreen(hwnd, &corner);
		Track(EncodingMenu(), corner);
	});
}

void MainWindow::AskLine() {
	OpenSheet({ .text = L"行番号", .number = true, .buttons = { L"移動", quit }, .enter = 0 }, [this](int button, const std::wstring &number) {
		if (button == 0 && !number.empty()) {
			Current().GoToLine(static_cast<int>(std::wcstol(number.c_str(), nullptr, 10)));
			SetFocus(Current().Window());	// 検索の欄からでも、移った行にすぐ書けるように
		}
	});
}

void MainWindow::ShowAbout() {
	OpenSheet({ .text = about, .buttons = { L"閉じる" }, .enter = 0 }, {});
}

void MainWindow::OpenFind(bool replace) {
	const Document &document = Current();
	const bool fromBody = GetFocus() == document.Window();
	const bool wasOpen = findBar.IsOpen();
	findBar.Open(replace);
	Layout();
	if (!wasOpen) {
		finder.Attach(&Current(), true);
	}
	// 今の一致を選んでいるだけなら、言葉も範囲も変えない
	if (fromBody && !finder.OnMatch()) {
		const LRESULT start = document.Send(SCI_GETSELECTIONSTART);
		const LRESULT length = document.Send(SCI_GETSELECTIONEND) - start;
		const bool lines = document.Send(SCI_LINEFROMPOSITION, start) != document.Send(SCI_LINEFROMPOSITION, start + length);
		if (lines) {
			finder.SetScope(true);
		}
		if (!lines && length > 0 && length <= static_cast<LRESULT>(FindBar::longest)) {
			const std::string text(reinterpret_cast<const char *>(document.Send(SCI_GETRANGEPOINTER, start, length)), static_cast<size_t>(length));
			findBar.SetSearch(findBar.Checked().regex ? Escaped(text) : text);
			Search();
		}
	}
	ShowCount();
	findBar.Focus();
}

void MainWindow::CloseFind() {
	findBar.Close();
	finder.Attach(&Current(), false);
	replaced.reset();
	notice.Dismiss();
	notice.Warn({});
	Layout();
}

void MainWindow::Search() {
	Current().Settle();
	replaced.reset();
	const FindBar::Conditions conditions = findBar.Checked();
	if (conditions.scope != finder.Scoped() && !finder.SetScope(conditions.scope)) {
		// オフにしたか、本文で何も選んでいないので、オンにならない。移ると、選び直した所が消え、続けて範囲にできない
		Forget();
		ShowCount();
		return;
	}
	finder.SetQuery({ findBar.Search(), conditions.matchCase, conditions.word, conditions.regex });
	finder.Seek();
	Forget();
	ShowCount();
}

void MainWindow::FindNext(bool forward) {
	Current().Settle();
	if (!findBar.Search().empty()) {
		Tell(finder.Next(forward), forward);
	} else if (findBar.IsOpen()) {
		findBar.Focus();
	} else {
		OpenFind(false);
	}
}

void MainWindow::Replace(bool all) {
	if (findBar.Search().empty()) {
		findBar.Focus();
		return;
	}
	if (!Current().Exact()) {
		TellReadOnly();
		return;
	}
	Current().Settle();
	const LRESULT before = replaced.value_or(Current().Send(SCI_GETUNDOCURRENT));
	const std::string text = findBar.Replacement();
	const Finder::Result result = all ? finder.ReplaceAll(text) : finder.Replace(text);
	if (result.replaced > 0) {
		replaced = before;
	}
	if (all && result.replaced > 0) {
		notice.Show(std::to_wstring(result.replaced) + L"件を置き換えました");
	} else {
		Tell(result, true);
	}
}

void MainWindow::Tell(const Finder::Result &result, bool forward) {
	if (!result.error.empty()) {
		if (findBar.IsOpen()) {
			notice.Warn(Wide(result.error));
		} else {
			notice.Show(Wide(result.error));	// 帯を閉じたままでは、直して消せない
		}
	} else if (result.moved == Finder::Moved::No) {
		notice.Show(L"見つかりません");
	} else {
		// 本文の1行目に移ったなら、お知らせの行の下になる
		const LRESULT y = Current().Send(SCI_POINTYFROMPOSITION, 0, Current().Send(SCI_GETSELECTIONSTART));
		if (result.moved == Finder::Moved::Yes || y + Scale(hwnd, above) < Scale(hwnd, Notice::height)) {
			notice.Dismiss();
		} else {
			notice.Show(forward ? L"先頭に戻りました" : L"末尾に戻りました");
		}
	}
}

void MainWindow::Forget() {
	notice.Dismiss();
	if (notice.Warning() != Wide(finder.Error())) {
		notice.Warn({});
	}
}

void MainWindow::ShowCount() {
	if (FindBar::Conditions conditions = findBar.Checked(); conditions.scope != finder.Scoped()) {
		conditions.scope = finder.Scoped();
		findBar.Check(conditions);
	}
	const bool wrong = !finder.Error().empty();
	const Finder::Count count = finder.Current();
	std::wstring text;
	if (wrong) {
		text = L"誤り";
	} else if (!findBar.Search().empty()) {
		text = (count.index > 0 ? std::to_wstring(count.index) : count.total > 0 ? L"–" : L"0") + L"/" + std::to_wstring(count.total);
		if (!count.finished) {
			text += count.total < Finder::countLimit ? L"…" : L"+";
		}
	}
	findBar.SetCount(std::move(text), wrong);
	if (wrong) {
		SetTimer(hwnd, reasonTimer, reasonDelay, nullptr);
	} else {
		KillTimer(hwnd, reasonTimer);
	}
}
