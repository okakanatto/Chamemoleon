// 隠した窓が、画面を撮っても写らないことを確かめる。
// 使い方：capture_test [写ったコマを残すフォルダー]
// 終了コード：0 合格、1 不合格、77 この環境では検査が成り立たない
// 結果は標準出力に書く。画面を持つexeなので、パイプかファイルにつないで動かす
#include "ScreenProbe.hpp"

#include "app/MainWindow.hpp"

#include <Scintilla.h>
#include <dwmapi.h>
#include <imm.h>
#include <msctf.h>
#include <ole2.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using probe::Count;

namespace {

constexpr int skipped = 77;	// ctest の SKIP_RETURN_CODE
constexpr UINT_PTR menuTimer = 1;
constexpr UINT_PTR dialogTimer = 2;

CaptureGuard *guard = nullptr;
MainWindow *window = nullptr;		// 本物の本体。空なら、検査用の窓で調べている
RECT area = {};
HWND backdropWindow = nullptr;
std::filesystem::path folder;
int passed = 0;
int failed = 0;
std::vector<std::string> workingMethods;	// 最初の確認で、背景も赤紫も正しく撮れた撮り方
std::vector<std::string> problems;			// いまの項目で見つかった問題
int confirmed = 0;							// いまの項目で、表示を確かめた窓の数
int unreadable = 0;							// そのうち、隠す設定の値を読めなかった数
std::atomic<int> early = 0;					// いまの項目で、表示の直前に、もう隠す設定が掛かっていた窓の数
std::atomic<int> late = 0;					// 見えるのに、掛かっていなかった窓の数
std::vector<std::string> coarse;			// 1コマだけ写っても気づけない間隔でしか撮れなかった項目

void Pump(int milliseconds) {
	const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
	for (;;) {
		MSG message;
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
		const ULONGLONG now = GetTickCount64();
		if (now >= end) {
			return;
		}
		MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(end - now), QS_ALLINPUT);
	}
}

bool AboveBackdrop(HWND hwnd) {
	while (hwnd && hwnd != backdropWindow) {
		hwnd = GetWindow(hwnd, GW_HWNDNEXT);
	}
	return hwnd != nullptr;
}

// 本当に出ていたかを確かめる。出ていなければ、写らなくて当たり前になる
void Confirm(HWND hwnd, const char *what) {
	const std::string name = what;
	RECT rect = {};
	RECT common = {};
	GetWindowRect(hwnd, &rect);
	IntersectRect(&common, &rect, &area);
	DWORD cloaked = 0;
	DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
	const std::optional<bool> actual = CaptureGuard::Actual(hwnd);
	if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
		problems.push_back(name + "が表示されていない");
	} else if (cloaked) {
		problems.push_back(name + "がDWMに伏せられている（" + std::to_string(cloaked) + "）");
	} else if ((common.right - common.left) * (common.bottom - common.top) < 1000) {
		problems.push_back(name + "が撮る範囲の外にある");
	} else if (!AboveBackdrop(hwnd)) {
		problems.push_back(name + "が背景の下にある" + (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST ? "" : "（最前面でない）"));
	} else if (actual && *actual != guard->Hidden()) {
		problems.push_back(name + (*actual ? "に隠す設定が残っている" : "に隠す設定が掛かっていない"));
	} else {
		confirmed++;
		unreadable += !actual;
	}
}

// 表示される直前にもう隠す設定が掛かっていて、消える直前まで残っているか。
// 一瞬だけの映り込みは撮り逃すことがあるので、撮った絵だけに頼らない
void CheckShowing(HWND hwnd, UINT message, LPARAM lParam) {
	if (message != WM_WINDOWPOSCHANGING || !guard || !guard->Hidden() || GetAncestor(hwnd, GA_PARENT) != GetDesktopWindow()) {
		return;
	}
	const UINT flags = reinterpret_cast<const WINDOWPOS *>(lParam)->flags;
	const bool showing = (flags & SWP_SHOWWINDOW) != 0;
	const bool hiding = (flags & SWP_HIDEWINDOW) && IsWindowVisible(hwnd);
	if (showing || hiding) {
		const bool covered = CaptureGuard::Actual(hwnd).value_or(false);
		early += showing && covered;
		late += !covered;
	}
}

// CaptureGuard より先に付ける。先に付けたフックほど後に呼ばれるので、掛けた後の値を読める
LRESULT CALLBACK OnShowing(int code, WPARAM wParam, LPARAM lParam) {
	if (code == HC_ACTION) {
		const auto &sent = *reinterpret_cast<const CWPSTRUCT *>(lParam);
		CheckShowing(sent.hwnd, sent.message, sent.lParam);
	}
	return CallNextHookEx(nullptr, code, wParam, lParam);
}

std::vector<HWND> Shown(const wchar_t *className) {
	struct Search {
		const wchar_t *name;
		std::vector<HWND> found;
	} search = { className, {} };
	EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM lParam) -> BOOL {
		auto &out = *reinterpret_cast<Search *>(lParam);
		wchar_t name[64] = L"";
		GetClassNameW(hwnd, name, 64);
		if (std::wcscmp(name, out.name) == 0 && IsWindowVisible(hwnd)) {
			out.found.push_back(hwnd);
		}
		return TRUE;
	}, reinterpret_cast<LPARAM>(&search));
	return search.found;
}

// サブメニューまで開いて、両方が出ているのを確かめてから閉じる
void CALLBACK OnMenuTimer(HWND hwnd, UINT, UINT_PTR, DWORD) {
	static int step = 0;
	static ULONGLONG since = 0;
	const std::vector<HWND> menus = Shown(L"#32768");
	const ULONGLONG now = GetTickCount64();
	if (since == 0) {
		since = now;
	}
	if (step == 0 && menus.size() == 1 && now - since >= 200) {
		constexpr UINT getMenu = 0x01E1;		// MN_GETHMENU
		const auto menu = reinterpret_cast<HMENU>(SendMessageW(menus[0], getMenu, 0, 0));
		for (int i = 0; i < GetMenuItemCount(menu); i++) {		// 開けるサブメニューのある項目まで。区切り線は、キーでは止まらない
			const UINT state = GetMenuState(menu, static_cast<UINT>(i), MF_BYPOSITION);
			if (state & MF_POPUP || !(state & MF_SEPARATOR)) {
				PostMessageW(hwnd, WM_KEYDOWN, VK_DOWN, 0);
			}
			if (GetSubMenu(menu, i) && !(LOBYTE(state) & MF_GRAYED)) {
				break;
			}
		}
		PostMessageW(hwnd, WM_KEYDOWN, VK_RIGHT, 0);
		step = 1;
		since = now;
		return;
	}
	const bool open = step == 1 && menus.size() >= 2;
	if ((open && now - since >= 300) || now - since >= 3000) {
		if (open) {
			for (const HWND menu : menus) {
				Confirm(menu, "メニュー");
			}
		} else {
			problems.push_back("メニューが開かない（" + std::to_string(menus.size()) + "枚）");
		}
		step = 0;
		since = 0;
		KillTimer(hwnd, menuTimer);
		EndMenu();
	}
}

void CALLBACK OnDialogTimer(HWND hwnd, UINT, UINT_PTR, DWORD) {
	static ULONGLONG started = 0;
	static ULONGLONG appeared = 0;
	const std::vector<HWND> dialogs = Shown(L"#32770");
	const ULONGLONG now = GetTickCount64();
	if (started == 0) {
		started = now;
	}
	if (!dialogs.empty() && appeared == 0) {
		appeared = now;
	}
	if (appeared != 0 && now - appeared >= 700) {
		for (const HWND dialog : dialogs) {
			Confirm(dialog, "ファイルを開く画面");
			PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
		}
	} else if (now - started >= 15000) {
		problems.push_back("ファイルを開く画面が出ない");
	} else {
		return;
	}
	started = 0;
	appeared = 0;
	KillTimer(hwnd, dialogTimer);
}

LRESULT CALLBACK MainProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
	if (guard) {
		if (const std::optional<LRESULT> result = guard->HandleMessage(hwnd, message, wParam, lParam)) {
			return *result;
		}
	}
	if (message == CaptureGuard::FailedMessage()) {
		problems.push_back("掛け損ねたという知らせが届いた（エラー " + std::to_string(lParam) + "）");
		return 0;
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

// 別スレッドの窓。フックは見張りたいスレッドごとに要るので、ここでは窓手続きで調べる
LRESULT CALLBACK OtherProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
	CheckShowing(hwnd, message, lParam);
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

void RegisterClasses() {
	WNDCLASSW type = {};
	type.hInstance = GetModuleHandleW(nullptr);
	type.hCursor = LoadCursor(nullptr, IDC_ARROW);
	type.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
	type.hbrBackground = CreateSolidBrush(RGB(255, 0, 255));
	type.lpfnWndProc = MainProc;
	type.lpszClassName = L"CaptureTestMain";
	RegisterClassW(&type);
	type.lpfnWndProc = OtherProc;
	type.lpszClassName = L"CaptureTestOther";
	RegisterClassW(&type);
	type.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
	type.lpszClassName = L"CaptureTestBlack";
	RegisterClassW(&type);
}

HWND CreateTopmost(const wchar_t *className, int offset) {
	return CreateWindowExW(WS_EX_TOPMOST, className, L"CaptureTest", WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX,
		area.left + 60 + offset, area.top + 60 + offset, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

HWND CreateMain(bool layered = true) {
	const HWND hwnd = CreateTopmost(L"CaptureTestMain", 0);
	guard->PrepareMain(hwnd);
	if (!layered) {
		SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
	}
	return hwnd;
}

void ShowMain(HWND hwnd, int command = SW_SHOW) {
	if (!guard->Show(hwnd, command)) {
		problems.push_back("Show が失敗した（エラー " + std::to_string(GetLastError()) + "）");
	}
}

void Print(const Count &count) {
	if (!count.usable) {
		std::printf("    %-6s 使えない：%s\n", count.method.c_str(), count.why.c_str());
		return;
	}
	std::printf("    %-6s %4dコマ  写った %d  黒 %d  間隔は最大 %.0fms", count.method.c_str(), count.frames,
		count.window, count.black, count.longestGap);
	if (count.missed > 0) {
		std::printf("  取りこぼし %d", count.missed);
	}
	if (count.failures > 0) {
		std::printf("  失敗 %d：%s", count.failures, count.why.c_str());
	}
	if (const RECT &at = count.first; !IsRectEmpty(&at)) {
		std::printf("  初めに写った所 %ld,%ld %ldx%ld", at.left, at.top, at.right - at.left, at.bottom - at.top);
	}
	std::printf("\n");
}

enum class Expect { Seen, Black, Unseen, Record };

bool RunOnce(const char *id, Expect expect, int windows, int showings, const std::function<void()> &action, int tries) {
	problems.clear();
	confirmed = 0;
	unreadable = 0;
	early = 0;
	late = 0;
	bool everyFrame = false;
	std::string blind;		// 目を離した時間のある撮り方
	bool watched = false;	// 途切れずに撮っていたものがある
	probe::Recorder recorder(area, folder);
	recorder.Start(std::wstring(id, id + std::strlen(id)));
	action();
	Pump(100);
	const std::vector<Count> counts = recorder.Stop();
	for (const Count &count : counts) {
		Print(count);
		bool working = false;
		for (const std::string &method : workingMethods) {
			working = working || method == count.method;
		}
		if (!working) {
			continue;
		}
		if (!count.usable || count.frames == 0) {
			problems.push_back(count.method + " で撮れなくなった（" + count.why + "）");
		} else if (expect == Expect::Seen && count.window == 0) {
			problems.push_back(count.method + " に写らない。検査が働いていない");
		} else if (expect == Expect::Black && count.black == 0) {
			problems.push_back(count.method + " で「黒い四角」と見分けられない");
		} else if (expect == Expect::Unseen && count.Seen()) {
			problems.push_back(count.method + " に写った");
		} else if (expect == Expect::Unseen && !count.Watched()) {
			blind += (blind.empty() ? "" : "、") + count.method;
		}
		watched = watched || count.Watched();
		everyFrame = everyFrame || count.everyFrame;
	}
	// どちらか1つでも、途切れずに撮っていれば、写ったものは見つかる
	const bool unsure = !blind.empty() && !watched;
	if (confirmed < windows) {
		problems.push_back("表示を確かめられた窓が " + std::to_string(confirmed) + "/" + std::to_string(windows));
	}
	if (expect == Expect::Unseen && late > 0) {
		problems.push_back("隠す設定のないまま、表示したか隠した窓が " + std::to_string(late));
	} else if (expect == Expect::Unseen && early < showings) {
		problems.push_back("表示の直前を確かめられた窓が " + std::to_string(early) + "/" + std::to_string(showings));
	}
	std::printf("    表示を確かめた窓 %d/%d", confirmed, windows);
	if (unreadable > 0) {
		std::printf("（うち %d は設定の値を読めない）", unreadable);
	}
	if (expect == Expect::Unseen) {
		std::printf("  表示の直前に隠してあった窓 %d/%d", early.load(), showings);
	}
	std::printf("\n");
	if (unsure && problems.empty() && tries > 1) {
		std::printf("    撮れない時間があったので、やり直す\n");
		return RunOnce(id, expect, windows, showings, action, tries - 1);
	}
	if (unsure) {
		problems.push_back(blind + " で撮れない時間があり、写っていないと言えない");
	}
	if (expect == Expect::Unseen && !everyFrame) {
		std::printf("    1コマだけ写っても、撮り逃したかもしれない\n");
		coarse.push_back(id);
	}
	for (const std::string &problem : problems) {
		std::printf("    ・%s\n", problem.c_str());
	}
	const bool ok = problems.empty();
	if (expect == Expect::Record) {
		std::printf("  記録だけ\n");
	} else {
		(ok ? passed : failed)++;
		std::printf("  %s\n", ok ? "合格" : "不合格");
	}
	return ok;
}

// action の始めから終わりまで撮り続けて判定する。撮るのが遅れて言い切れないだけなら、2回までやり直す。
// windows は表示を確かめるはずの窓の数、showings は新しく表示されるはずの窓の数
bool Run(const char *id, const char *name, Expect expect, int windows, int showings, const std::function<void()> &action) {
	std::printf("[%s] %s\n", id, name);
	return RunOnce(id, expect, windows, showings, action, 3);
}

// パネルを押す。値は、96dpiでの場所
void PressPanel(HWND hwnd, int x, int y = 20) {
	const POINT at = { Scale(hwnd, x), Scale(hwnd, y) };
	const HWND panel = ChildWindowFromPointEx(hwnd, at, CWP_SKIPINVISIBLE);
	SendMessageW(panel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(at.x, at.y));
	SendMessageW(panel, WM_LBUTTONUP, 0, MAKELPARAM(at.x, at.y));
}

void Order(Command command) {
	SendMessageW(window->Window(), WM_COMMAND, static_cast<WPARAM>(command), 0);
}

// パネルの目を押して切り替える
void Switch(HWND hwnd, bool hidden) {
	if (guard->Hidden() == hidden) {
		return;		// やり直すとき
	}
	PressPanel(hwnd, hidden ? 58 : 86);
}

void OpenMenu(HWND hwnd) {
	if (window) {
		SetForegroundWindow(hwnd);
		SetTimer(hwnd, menuTimer, 20, OnMenuTimer);
		Order(Command::Menu);
		Pump(150);
		return;
	}
	const HMENU deepest = CreatePopupMenu();
	AppendMenuW(deepest, MF_STRING, 11, L"サブメニューの項目 1");
	AppendMenuW(deepest, MF_STRING, 12, L"サブメニューの項目 2");
	const HMENU menu = CreatePopupMenu();
	AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(deepest), L"サブメニュー");
	AppendMenuW(menu, MF_STRING, 1, L"項目 1");
	AppendMenuW(menu, MF_STRING, 2, L"項目 2");
	SetForegroundWindow(hwnd);
	SetTimer(hwnd, menuTimer, 20, OnMenuTimer);
	// 窓と重ならない所に出す
	TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD, area.left + 500, area.top + 100, hwnd, nullptr);
	KillTimer(hwnd, menuTimer);
	DestroyMenu(menu);
	Pump(150);
}

void OpenDialog(HWND hwnd, Command command = Command::Open) {
	if (window) {
		SetTimer(hwnd, dialogTimer, 20, OnDialogTimer);
		Order(command);
		Pump(300);
		return;
	}
	IFileOpenDialog *dialog = nullptr;
	const HRESULT result = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER,
		__uuidof(IFileOpenDialog), reinterpret_cast<void **>(&dialog));
	if (FAILED(result)) {
		problems.push_back("ファイルを開く画面を作れない（" + probe::Hex(result) + "）");
		return;
	}
	FILEOPENDIALOGOPTIONS options = 0;
	dialog->GetOptions(&options);
	dialog->SetOptions(options | FOS_DONTADDTORECENT | FOS_FORCEFILESYSTEM);
	SetTimer(hwnd, dialogTimer, 20, OnDialogTimer);
	dialog->Show(hwnd);
	KillTimer(hwnd, dialogTimer);
	dialog->Release();
	Pump(300);
}

// 窓を隠す処理のことを知らない別スレッドが、普通に出す窓
class OtherWindow {
public:
	OtherWindow() : thread([this] {
		const HWND hwnd = CreateTopmost(L"CaptureTestOther", 40);
		ShowWindow(hwnd, SW_SHOWNOACTIVATE);
		shown = hwnd;
		while (!closing) {
			Pump(20);
		}
		DestroyWindow(hwnd);
	}) {
		while (!shown) {
			Pump(20);
		}
	}
	~OtherWindow() {
		closing = true;
		thread.join();
	}
	OtherWindow(const OtherWindow &) = delete;
	OtherWindow &operator=(const OtherWindow &) = delete;
	HWND Handle() const { return shown; }

private:
	std::atomic<HWND> shown = nullptr;
	std::atomic<bool> closing = false;
	std::thread thread;
};

void ShowFromOtherThread() {
	{
		const OtherWindow other;
		Pump(250);
		Confirm(other.Handle(), "別スレッドの窓");
	}
	Pump(100);
}

// 応答しないままにする。Windowsが、直前の絵を貼った別の窓を代わりに出すことがある
void Hang(HWND hwnd) {
	std::atomic<bool> hung = false;
	std::atomic<bool> done = false;
	std::thread user([&] {
		RECT rect = {};
		GetWindowRect(hwnd, &rect);
		POINT before = {};
		GetCursorPos(&before);
		SetCursorPos((rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2);
		INPUT click[2] = {};
		click[0].type = INPUT_MOUSE;
		click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
		click[1].type = INPUT_MOUSE;
		click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
		while (!done) {
			SendInput(2, click, sizeof(INPUT));
			hung = hung || IsHungAppWindow(hwnd);
			Sleep(500);
		}
		SetCursorPos(before.x, before.y);
	});
	Sleep(9000);
	done = true;
	user.join();
	if (!hung) {
		problems.push_back("応答なしにならない");
	}
	Pump(300);
	Confirm(hwnd, "窓");
}

// byKey なら、キーでの切り替えと同じ。手前にあったアプリを変えずに、最小化して戻す
void MinimiseAndRestore(HWND hwnd, int times, bool byKey = false) {
	for (int i = 0; i < times; i++) {
		byKey ? Order(Command::Minimize) : static_cast<void>(ShowWindow(hwnd, SW_MINIMIZE));
		Pump(200);
		if (!IsIconic(hwnd)) {
			problems.push_back("最小化されない");
		}
		byKey ? Order(Command::Minimize) : static_cast<void>(ShowWindow(hwnd, SW_RESTORE));
		Pump(250);
		Confirm(hwnd, "窓");
	}
}

void HideAndShow(HWND hwnd, int times) {
	for (int i = 0; i < times; i++) {
		ShowMain(hwnd, SW_HIDE);
		Pump(150);
		ShowMain(hwnd);
		Pump(200);
		Confirm(hwnd, "窓");
	}
}

// 「調整」の面を開き、透明度の溝を押していく。幅400では、右端のボタンが「調整」
void SetTransparency(HWND hwnd) {
	RECT client = {};
	GetClientRect(hwnd, &client);
	const int width = static_cast<int>(Unscale(hwnd, client.right));
	PressPanel(hwnd, width < 406 ? 220 : 384);
	for (const int x : { 100, 160, width - 80, 60 }) {
		PressPanel(hwnd, x, 118);
		Pump(150);
		Confirm(hwnd, "窓");
	}
	PressPanel(hwnd, width < 406 ? 220 : 384);
}

// 日本語入力をオンにする。この環境に Microsoft IME がなければ false
bool UseJapanese(HWND editor) {
	constexpr CLSID ime = { 0x03B5835F, 0xF03C, 0x411B, { 0x9C, 0xE2, 0xAA, 0x23, 0xE1, 0x17, 0x1E, 0x36 } };
	constexpr GUID profile = { 0xA76C93D9, 0x5523, 0x4E90, { 0xAA, 0xFA, 0x4D, 0xB1, 0x12, 0xF9, 0xAC, 0x76 } };
	constexpr DWORD forProcess = 0x10000000 | 0x00000004;		// TF_IPPMF_FORPROCESS と TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE
	Microsoft::WRL::ComPtr<ITfInputProcessorProfileMgr> profiles;
	LoadKeyboardLayoutW(L"00000411", KLF_ACTIVATE | KLF_SETFORPROCESS);
	if (FAILED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITfInputProcessorProfileMgr), reinterpret_cast<void **>(profiles.GetAddressOf())))
		|| FAILED(profiles->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR, 0x0411, ime, profile, nullptr, forProcess))) {
		return false;
	}
	Pump(1000);
	const HIMC context = ImmGetContext(editor);
	ImmSetOpenStatus(context, TRUE);
	ImmSetConversionStatus(context, IME_CMODE_NATIVE | IME_CMODE_FULLSHAPE | IME_CMODE_ROMAN, IME_SMODE_PHRASEPREDICT);
	ImmReleaseContext(editor, context);
	Pump(500);
	return true;
}

// 順に押し、逆の順に離す
void Send(const std::vector<WORD> &keys) {
	std::vector<INPUT> inputs(keys.size() * 2);
	for (size_t i = 0; i < inputs.size(); i++) {
		const bool up = i >= keys.size();
		inputs[i].type = INPUT_KEYBOARD;
		inputs[i].ki.wVk = keys[up ? inputs.size() - 1 - i : i];
		inputs[i].ki.wScan = static_cast<WORD>(MapVirtualKeyW(inputs[i].ki.wVk, MAPVK_VK_TO_VSC));
		inputs[i].ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
	}
	SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

void Press(WORD key) {
	Send({ key });
	Pump(100);
}

// 今の入力欄に実際に打って変換し、候補の一覧が、別の窓ではなく、その窓の中に出ることと、終えると消えることを確かめる
void Convert(HWND hwnd) {
	const HWND editor = GetFocus();
	if (!Candidates::Of(editor)) {
		problems.push_back("候補の一覧を受け持つものがない");
		return;
	}
	const Candidates &candidates = *Candidates::Of(editor);
	const auto listed = [&](size_t least) {
		Pump(500);
		Confirm(hwnd, "窓");
		std::printf("    自前の一覧 %zu件\n", candidates.Shown().items.size());
		RECT place = {};
		GetWindowRect(candidates.Window(), &place);
		if (candidates.Shown().items.size() < least || !IsWindowVisible(candidates.Window())) {
			problems.push_back("候補の一覧が、窓の中に出ない");
		} else if (WindowFromPoint({ (place.left + place.right) / 2, (place.top + place.bottom) / 2 }) != candidates.Window()) {
			problems.push_back("候補の一覧が、ほかの部品の下に隠れている");
		}
		for (const HWND each : Shown(L"mscandui40.candidate")) {
			RECT area = {};
			if (GetWindowRect(each, &area) && !IsRectEmpty(&area)) {		// 出していない間も、大きさ0で残っている
				std::printf("    標準の一覧 %ldx%ld\n", area.right - area.left, area.bottom - area.top);
				problems.push_back("標準の候補の一覧が出ている");
			}
		}
	};
	const HKL keyboard = GetKeyboardLayout(0);
	if (!UseJapanese(editor)) {
		problems.push_back("日本語入力を使えない");
		return;
	}
	const auto convert = [&] {
		for (const char key : std::string("KISYANOKISYA")) {
			Press(static_cast<WORD>(key));
		}
		Press(VK_SPACE);
		Press(VK_SPACE);
		listed(5);
	};
	const auto gone = [&](const char *when) {
		Pump(200);
		if (IsWindowVisible(candidates.Window())) {
			problems.push_back(std::string(when) + "、一覧が残る");
		}
	};
	convert();
	Press(VK_DOWN);
	listed(5);
	Press(VK_RETURN);
	gone("確定しても");
	convert();
	Press(VK_ESCAPE);
	gone("変換をやめても");
	for (int i = 0; i < 3; i++) {
		Press(VK_ESCAPE);
	}
	gone("打つのをやめても");
	ActivateKeyboardLayout(keyboard, KLF_SETFORPROCESS);
}

void ConvertInBody(HWND hwnd) {
	MinimiseAndRestore(hwnd, 1);		// 手前に出て、キーを受ける
	SetFocus(window->Current().Window());
	Convert(hwnd);
}

// ファイルを開く画面の、ファイル名の欄で変換する
// ファイルを開く画面の、ファイル名の欄か、検索の欄で変換する
void ConvertInDialog(HWND hwnd, bool search) {
	MinimiseAndRestore(hwnd, 1);
	static int turns;
	static bool moving;		// これから検索の欄へ移る
	static HWND before;		// その前にいた欄
	turns = 0;
	moving = search;
	before = nullptr;
	SetTimer(hwnd, dialogTimer, 50, [](HWND owner, UINT, UINT_PTR id, DWORD) {
		const std::vector<HWND> dialogs = Shown(L"#32770");
		const bool arrived = !dialogs.empty() && GetFocus() != before;
		if (++turns < 20 || (!arrived && turns < 300)) {		// 出て、落ち着くまで待つ
			return;
		}
		if (arrived && std::exchange(moving, false)) {
			before = GetFocus();
			turns = 0;
			Send({ VK_CONTROL, 'E' });		// ここで待つと、画面がキーを受け取れない
			return;
		}
		KillTimer(owner, id);
		if (arrived) {
			Convert(dialogs[0]);
		} else {
			problems.push_back(before ? "検索の欄へ移れない" : "ファイルを開く画面が出ない");
		}
		if (!dialogs.empty()) {
			PostMessageW(dialogs[0], WM_COMMAND, IDCANCEL, 0);
		}
	});
	Order(Command::Open);
	Pump(300);
}

// 最大化して、最前面を外し、付け直す。外している間は背景の下に入るので、付け直した後だけを確かめる
void TogglePin(HWND hwnd) {
	MinimiseAndRestore(hwnd, 1);		// 手前に出る。手前にないと、最前面にするのを断られることがある
	ShowWindow(hwnd, SW_MAXIMIZE);
	Pump(300);
	Confirm(hwnd, "最大化した窓");
	Order(Command::Pin);
	Pump(300);
	Order(Command::Pin);
	Pump(300);
	Confirm(hwnd, "最前面に戻した窓");
	ShowWindow(hwnd, SW_RESTORE);
	Pump(300);
	Confirm(hwnd, "窓");
}

bool OnWine() {
	return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
}

void PrintEnvironment() {
	OSVERSIONINFOW version = {};
	version.dwOSVersionInfoSize = sizeof(version);
	using GetVersion = LONG(WINAPI *)(OSVERSIONINFOW *);
	const auto getVersion = reinterpret_cast<GetVersion>(
		reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
	if (getVersion) {
		getVersion(&version);
	}
	DWORD session = 0;
	ProcessIdToSessionId(GetCurrentProcessId(), &session);
	BOOL composed = FALSE;
	DwmIsCompositionEnabled(&composed);
	BOOL animation = FALSE;
	SystemParametersInfoW(SPI_GETMENUANIMATION, 0, &animation, 0);
	std::printf("Windows %lu.%lu.%lu%s  セッション %lu（画面につながっているのは %lu）  SM_REMOTESESSION %d\n",
		version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber, OnWine() ? "（Wine）" : "",
		session, WTSGetActiveConsoleSessionId(), GetSystemMetrics(SM_REMOTESESSION));
	std::printf("画面 %dx%d  モニター %d  DWMの合成 %s  メニューの動き %s\n", GetSystemMetrics(SM_CXSCREEN),
		GetSystemMetrics(SM_CYSCREEN), GetSystemMetrics(SM_CMONITORS), composed ? "あり" : "なし", animation ? "あり" : "なし");
}

int Skip(const std::string &reason) {
	std::printf("\n検査が成り立たない：%s\n", reason.c_str());
	return skipped;
}

int Finish() {
	std::printf("\n合格 %d  不合格 %d\n", passed, failed);
	if (!coarse.empty()) {
		std::printf("1コマだけの映り込みは、撮った絵では確かめられていない項目：");
		for (const std::string &id : coarse) {
			std::printf(" %s", id.c_str());
		}
		std::printf("\n");
	}
	if (failed > 0 && CaptureGuard::CheckSupport() == CaptureGuard::Support::RemoteSession) {
		return Skip("リモートデスクトップの中では、隠す設定が保証されない");
	}
	return failed > 0 ? 1 : 0;
}

// 背景だけのときは緑、隠さない窓を出すと赤紫。両方できた撮り方だけを使う
std::string FindMethods() {
	probe::Recorder recorder(area, folder);
	Pump(500);
	const std::vector<Count> before = recorder.Once(L"0-background");
	guard->SetHidden(false);
	const HWND hwnd = CreateMain();
	ShowMain(hwnd);
	Pump(500);
	const std::vector<Count> after = recorder.Once(L"0-window");
	DestroyWindow(hwnd);
	guard->SetHidden(true);
	Pump(300);
	std::string reason;
	for (size_t i = 0; i < before.size(); i++) {
		const Count &count = before[i];
		std::string why;
		if (!count.usable || count.frames == 0) {
			why = count.why.empty() ? "1コマも撮れない" : count.why;
		} else if (count.Seen()) {
			why = std::string("緑の背景を出したのに「") + probe::Name(count.last) + "」になる";
		} else if (after[i].magenta == 0) {
			why = std::string("隠していない赤紫の窓を出したのに「") + probe::Name(after[i].last) + "」になる";
		}
		std::printf("撮り方 %-6s %s\n", count.method.c_str(), why.empty() ? "使える" : ("使えない：" + why).c_str());
		if (why.empty()) {
			workingMethods.push_back(count.method);
		} else {
			reason += (reason.empty() ? "" : "、") + count.method + " は" + why;
		}
	}
	return workingMethods.empty() || !OnWine() ? reason : "";	// Wineでは、片方しか使えない
}

void ShowControl(const char *id, const char *name) {
	const HWND hwnd = CreateMain();
	Run(id, name, Expect::Seen, 1, 0, [&] {
		ShowMain(hwnd);
		Pump(300);
		Confirm(hwnd, "窓");
	});
	DestroyWindow(hwnd);
	Pump(200);
}

int Test() {
	if (!SetWindowsHookExW(WH_CALLWNDPROC, OnShowing, nullptr, GetCurrentThreadId())) {
		std::printf("表示の直前を見張れない（エラー %lu）\n", GetLastError());
		return 1;
	}
	CaptureGuard own;
	guard = &own;
	if (CaptureGuard::CheckSupport() == CaptureGuard::Support::OldWindows) {
		return Skip("Windowsが古く、隠す設定がない");
	}
	probe::Backdrop backdrop;
	if (!backdrop.Open(probe::Backdrop::DefaultArea())) {
		return Skip("緑の背景を出せない");
	}
	area = backdrop.Area();
	backdropWindow = backdrop.Window();
	// 右下の隅は、デスクトップを見せる仕掛けがあるので避ける
	SetCursorPos(GetSystemMetrics(SM_CXSCREEN) - 1, GetSystemMetrics(SM_CYSCREEN) / 2);
	const std::string reason = FindMethods();
	if (!reason.empty()) {
		return Skip(reason);
	}
	if (!own.Hidden()) {
		std::printf("「見えない」から始まっていない\n");
		return 1;
	}
	std::printf("\n");

	// まず隠さずに出し、写ることを確かめる。ここが写らないと、後の「写らない」に意味がない
	own.SetHidden(false);
	ShowControl("a1", "隠さない窓は写る");
	HWND hwnd = CreateMain();
	Run("g0", "隠さないメニューは写る", Expect::Seen, 2, 0, [&] { OpenMenu(hwnd); });
	Run("h0", "隠さない「ファイルを開く」画面は写る", Expect::Seen, 1, 0, [&] { OpenDialog(hwnd); });
	Run("i0", "隠さない別スレッドの窓は写る", Expect::Seen, 1, 0, [&] { ShowFromOtherThread(); });
	DestroyWindow(hwnd);
	hwnd = CreateTopmost(L"CaptureTestBlack", 0);
	Run("k0", "真っ黒な窓は「黒い四角」と見分ける", Expect::Black, 1, 0, [&] {
		ShowMain(hwnd);
		Pump(300);
		Confirm(hwnd, "黒い窓");
	});
	DestroyWindow(hwnd);
	own.SetHidden(true);
	Pump(300);

	// ここからは、本物の本体で調べる。メニューのサブメニューを開けるよう、ファイルを1つ開いておく
	const std::filesystem::path text = std::filesystem::temp_directory_path() / L"capture_test.txt";
	std::ofstream(text) << "text\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\ntext";
	{
		// 裏で動くプログラムは、できている窓を最前面にしようとしても断られることがある。初めから最前面として作る
		MainWindow real(GetModuleHandleW(nullptr), own, {}, WS_EX_TOPMOST);
		window = &real;
		hwnd = real.Window();
		real.Open({ text.wstring() });
		SetWindowPos(hwnd, nullptr, area.left + 60, area.top + 60, 400, 300, SWP_NOACTIVATE | SWP_NOZORDER);
		const bool shown = Run("b", "隠して表示する", Expect::Unseen, 1, 1, [&] {
			ShowMain(hwnd, SW_HIDE);	// やり直すとき
			ShowMain(hwnd);
			Pump(500);
			Confirm(hwnd, "窓");
		});
		if (!shown && OnWine() && !IsWindowVisible(hwnd)) {
			return Skip("Wineには、画面の共有から隠す機能がない");
		}
		Run("c", "最小化して戻す、を5回", Expect::Unseen, 5, 5, [&] { MinimiseAndRestore(hwnd, 5); });
		Run("d", "隠して出し直す、を5回", Expect::Unseen, 5, 5, [&] { HideAndShow(hwnd, 5); });
		Run("e", "「調整」の面を開き、透明度を変える", Expect::Unseen, 4, 0, [&] { SetTransparency(hwnd); });
		{
			// 切り替えは、開いている窓のすべてに効く
			const OtherWindow other;
			Run("f1", "「見える」に切り替えると写る", Expect::Seen, 2, 0, [&] {
				Switch(hwnd, false);
				Pump(300);
				Confirm(hwnd, "窓");
				Confirm(other.Handle(), "別スレッドの窓");
			});
			Switch(hwnd, true);
			Pump(300);
			Run("f2", "「見えない」に戻すと消える", Expect::Unseen, 2, 0, [&] {
				Pump(300);
				Confirm(hwnd, "窓");
				Confirm(other.Handle(), "別スレッドの窓");
			});
		}
		Run("g", "メニューを3回開く", Expect::Unseen, 6, 6, [&] {
			for (int i = 0; i < 3; i++) {
				OpenMenu(hwnd);
			}
		});
		Run("h", "ファイルを開く画面、保存する画面、フォントを選ぶ画面を出す", Expect::Unseen, 3, 3, [&] {
			OpenDialog(hwnd, Command::Open);
			OpenDialog(hwnd, Command::SaveAs);
			OpenDialog(hwnd, Command::Font);
		});
		Run("i", "別スレッドの窓を3回出す", Expect::Unseen, 3, 3, [&] {
			for (int i = 0; i < 3; i++) {
				ShowFromOtherThread();
			}
		});
		Run("l", "9秒間、応答しない", Expect::Unseen, 1, 0, [&] { Hang(hwnd); });
		Run("m", "最大化し、最前面を外して、付け直す", Expect::Unseen, 4, 1, [&] { TogglePin(hwnd); });
		Run("p", "「映らないか確かめる」が、映っていないと答える", Expect::Unseen, 1, 0, [&] {
			Order(Command::Look);
			Confirm(hwnd, "窓");
			if (CaptureGuard::Look(hwnd) != CaptureGuard::Seen::Hidden) {
				problems.push_back("映っていないとは答えなかった");
			}
		});
		Run("n", "キーで最小化して戻す、を5回", Expect::Unseen, 5, 5, [&] { MinimiseAndRestore(hwnd, 5, true); });
		Run("o", "文字送りをしながら、キー操作の一覧を出す", Expect::Unseen, 2, 0, [&] {
			Order(Command::Play);
			Pump(1000);
			Confirm(hwnd, "窓");
			Order(Command::Keys);
			Pump(300);
			Confirm(hwnd, "窓");
			Order(Command::Play);
		});
		Run("q", "日本語を打って変換し、候補を出す", Expect::Unseen, 4, 1, [&] { ConvertInBody(hwnd); });
		Run("r", "ファイルを開く画面の、ファイル名の欄で変換する", Expect::Unseen, 4, 2, [&] { ConvertInDialog(hwnd, false); });
		Run("s", "ファイルを開く画面の、検索の欄で変換する", Expect::Unseen, 4, 2, [&] { ConvertInDialog(hwnd, true); });
		window = nullptr;
	}
	std::error_code ignored;
	std::filesystem::remove(text, ignored);
	Pump(200);

	hwnd = CreateMain(false);
	Run("j1", "WS_EX_LAYERED なしで、最小化して戻す、を5回", Expect::Record, 5, 0, [&] {
		ShowMain(hwnd);
		Pump(200);
		MinimiseAndRestore(hwnd, 5);
	});
	Run("j2", "WS_EX_LAYERED なしで、隠して出し直す、を5回", Expect::Record, 5, 0, [&] { HideAndShow(hwnd, 5); });
	DestroyWindow(hwnd);

	own.SetHidden(false);
	ShowControl("a2", "隠さない窓は、最後でも写る");
	return Finish();
}

}

// コンソールのexeでは、窓が出た知らせが順番待ちで届くことがある。本体と同じ、画面を持つexeとして作る
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
	if (const std::optional<int> code = probe::Backdrop::RunIfAsked()) {
		return *code;
	}
	SetConsoleOutputCP(CP_UTF8);
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	const std::vector<std::wstring> args = probe::Arguments();
	if (args.size() > 1) {
		folder = args[1];
		std::error_code ignored;
		std::filesystem::create_directories(folder, ignored);
	}
	// メニューや画面が閉じずに止まっても、必ず終わるようにする
	std::thread([] {
		Sleep(180 * 1000);
		std::printf("\n時間切れ\n");
		TerminateProcess(GetCurrentProcess(), 1);
	}).detach();
	PrintEnvironment();
	RegisterClasses();
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	const int code = Test();
	Scintilla_ReleaseResources();
	OleUninitialize();
	return code;
}
