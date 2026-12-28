#include "CaptureGuard.hpp"

#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace {

// フックの関数には持ち主を渡せないので、ここに置く。別スレッドからも読む
std::atomic<bool> hiddenNow = true;
std::atomic<HWND> mainWindow = nullptr;
std::atomic<CaptureGuard::Support (*)()> support = CaptureGuard::CheckSupport;

// 今の値を読み、違うときだけ掛ける。同じ値を掛け直すだけでも、空白の四角が出ることがある
bool Apply(HWND hwnd) {
	if (hiddenNow && support.load()() != CaptureGuard::Support::Ok) {
		SetLastError(ERROR_NOT_SUPPORTED);
		return false;
	}
	const DWORD wanted = hiddenNow ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
	DWORD now = 0;
	if (GetWindowDisplayAffinity(hwnd, &now) && now == wanted) {
		return true;
	}
	return SetWindowDisplayAffinity(hwnd, wanted) != FALSE;
}

void Report(HWND hwnd, DWORD error) {
	const HWND owner = mainWindow;
	if (owner) {
		PostMessageW(owner, CaptureGuard::FailedMessage(), reinterpret_cast<WPARAM>(hwnd), static_cast<LPARAM>(error));
	}
}

void Cover(HWND hwnd) {
	if (!Apply(hwnd)) {
		Report(hwnd, GetLastError());
	}
}

// 掛けられるのは、親がデスクトップの窓だけ
bool TopLevel(HWND hwnd) {
	return hwnd && GetAncestor(hwnd, GA_PARENT) == GetDesktopWindow();
}

// 窓が表示される直前。ファイルを開く画面もメニューもここを通る
LRESULT CALLBACK OnSent(int code, WPARAM wParam, LPARAM lParam) {
	if (code == HC_ACTION) {
		const auto &sent = *reinterpret_cast<const CWPSTRUCT *>(lParam);
		const bool showing = (sent.message == WM_SHOWWINDOW && sent.wParam)
			|| (sent.message == WM_WINDOWPOSCHANGING
				&& (reinterpret_cast<const WINDOWPOS *>(sent.lParam)->flags & SWP_SHOWWINDOW));
		if (showing && TopLevel(sent.hwnd)) {
			Cover(sent.hwnd);
			// タスクバーとAlt+Tabの縮小表示を、中身ではなくアイコンにする。ファイルを開く画面にも要る
			const BOOL on = TRUE;
			DwmSetWindowAttribute(sent.hwnd, DWMWA_FORCE_ICONIC_REPRESENTATION, &on, sizeof(on));
		}
	}
	return CallNextHookEx(nullptr, code, wParam, lParam);
}

// このスレッドを見張るフック。スレッドが終わると、Windowsが外す
thread_local HHOOK messageHook = nullptr;

bool WatchThread() {
	if (!messageHook) {
		messageHook = SetWindowsHookExW(WH_CALLWNDPROC, OnSent, nullptr, GetCurrentThreadId());
	}
	return messageHook != nullptr;
}

// 窓を作ったり出したりしたスレッドの中で、すぐに呼ばれる
void CALLBACK OnWindow(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object, LONG child, DWORD, DWORD) {
	if (object != OBJID_WINDOW || child != CHILDID_SELF || !TopLevel(hwnd)) {
		return;
	}
	if (event == EVENT_OBJECT_CREATE) {
		// 別スレッドの窓も、表示される直前に掛けられるようにする。作っただけの窓には掛けない
		WatchThread();
	} else if (event == EVENT_OBJECT_SHOW && IsWindowVisible(hwnd)) {
		Cover(hwnd);
	}
}

BOOL CALLBACK CoverOwn(HWND hwnd, LPARAM) {
	DWORD process = 0;
	GetWindowThreadProcessId(hwnd, &process);
	if (process == GetCurrentProcessId() && IsWindowVisible(hwnd)) {
		Cover(hwnd);
	}
	return TRUE;
}

BOOL CALLBACK CoverMenu(HWND hwnd, LPARAM) {
	wchar_t name[16] = L"";
	GetClassNameW(hwnd, name, 16);
	if (std::wcscmp(name, L"#32768") == 0 && IsWindowVisible(hwnd)) {
		Cover(hwnd);
	}
	return TRUE;
}

void CoverMenus() {
	EnumThreadWindows(GetCurrentThreadId(), CoverMenu, 0);
}

UINT CoverMenusMessage() {
	static const UINT message = RegisterWindowMessageW(L"Chamemoleon.CoverMenus");
	return message;
}

HICON WindowIcon(HWND hwnd) {
	const auto icon = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, ICON_BIG, 0));
	return icon ? icon : reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
}

struct Picture {
	HBITMAP bitmap = nullptr;
	uint32_t *pixels = nullptr;
};

Picture CreatePicture(int width, int height, int fill) {
	BITMAPINFO info = {};
	info.bmiHeader.biSize = sizeof(info.bmiHeader);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void *bits = nullptr;
	const HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (!bitmap) {
		return {};
	}
	std::memset(bits, fill, static_cast<size_t>(width) * height * 4);
	return { bitmap, static_cast<uint32_t *>(bits) };
}

void DrawIconOn(HBITMAP bitmap, HICON icon, int x, int y, int side) {
	const HDC dc = CreateCompatibleDC(nullptr);
	const HGDIOBJ old = SelectObject(dc, bitmap);
	DrawIconEx(dc, x, y, icon, side, side, 0, nullptr, DI_NORMAL);
	SelectObject(dc, old);
	DeleteDC(dc);
	GdiFlush();
}

// アイコンだけを真ん中に描いた、背景の透ける画像。使い終えたら DeleteObject する
HBITMAP IconPicture(HWND hwnd, SIZE size) {
	if (size.cx <= 0 || size.cy <= 0) {
		return nullptr;
	}
	const Picture picture = CreatePicture(size.cx, size.cy, 0);
	const int side = static_cast<int>(std::min({ size.cx / 2, size.cy / 2, 256L }));
	const HICON original = WindowIcon(hwnd);
	if (!picture.bitmap || !original || side < 1) {
		return picture.bitmap;
	}
	// 引き伸ばすとぼけるので、リソースから近い大きさを読み直す
	const auto reloaded = static_cast<HICON>(CopyImage(original, IMAGE_ICON, side, side, LR_COPYFROMRESOURCE));
	const HICON icon = reloaded ? reloaded : original;
	const int left = (size.cx - side) / 2;
	const int top = (size.cy - side) / 2;
	DrawIconOn(picture.bitmap, icon, left, top, side);

	// GDIが書くアルファはアイコンの作りで変わる。黒と白の上に描いた差から求め直す
	const Picture onWhite = CreatePicture(side, side, 0xFF);
	if (onWhite.bitmap) {
		DrawIconOn(onWhite.bitmap, icon, 0, 0, side);
		for (int y = 0; y < side; y++) {
			uint32_t *row = picture.pixels + static_cast<size_t>(size.cx) * (top + y) + left;
			const uint32_t *white = onWhite.pixels + static_cast<size_t>(side) * y;
			for (int x = 0; x < side; x++) {
				const int alpha = std::clamp(255 - (GetGValue(white[x]) - GetGValue(row[x])), 0, 255);
				uint32_t out = static_cast<uint32_t>(alpha) << 24;
				for (int shift = 0; shift < 24; shift += 8) {
					out |= std::min((row[x] >> shift) & 0xFF, static_cast<uint32_t>(alpha)) << shift;
				}
				row[x] = out;
			}
		}
		DeleteObject(onWhite.bitmap);
	}
	if (reloaded) {
		DestroyIcon(reloaded);
	}
	return picture.bitmap;
}

// 戻ったときの中身の大きさ。最小化中の GetClientRect は 0 になる
SIZE RestoredClientSize(HWND hwnd) {
	RECT rect = {};
	if (!IsIconic(hwnd)) {
		GetClientRect(hwnd, &rect);
		return { rect.right, rect.bottom };
	}
	WINDOWPLACEMENT placement = {};
	placement.length = sizeof(placement);
	GetWindowPlacement(hwnd, &placement);
	rect = placement.rcNormalPosition;
	if (placement.flags & WPF_RESTORETOMAXIMIZED) {
		MONITORINFO monitor = {};
		monitor.cbSize = sizeof(monitor);
		if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
			rect = monitor.rcWork;
		}
	}
	RECT frame = {};
	const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)) & ~static_cast<DWORD>(WS_MINIMIZE);
	const DWORD extended = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
	AdjustWindowRectExForDpi(&frame, style, GetMenu(hwnd) != nullptr, extended, GetDpiForWindow(hwnd));
	return { (rect.right - rect.left) - (frame.right - frame.left), (rect.bottom - rect.top) - (frame.bottom - frame.top) };
}

}

CaptureGuard::Support CaptureGuard::CheckSupport() {
	using GetVersion = LONG(WINAPI *)(OSVERSIONINFOW *);
	OSVERSIONINFOW version = {};
	version.dwOSVersionInfoSize = sizeof(version);
	const auto getVersion = reinterpret_cast<GetVersion>(
		reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
	if (!getVersion || getVersion(&version) != 0 || version.dwBuildNumber < 19041) {
		return Support::OldWindows;
	}
	return GetSystemMetrics(SM_REMOTESESSION) ? Support::RemoteSession : Support::Ok;
}

CaptureGuard::CaptureGuard(Support (*check)()) {
	support = check;
	hiddenNow = true;
	// 5秒応答しないと、Windowsは別の窓を代わりに出す。このプロセスの窓ではないので隠せず、黒い四角で映る
	DisableProcessWindowsGhosting();
	// INCONTEXT は窓を出したスレッドでその場で呼ばれる。OUTOFCONTEXT は順番待ちになり、その間は映るので、代わりには使わない
	windowHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, GetModuleHandleW(nullptr), OnWindow,
		GetCurrentProcessId(), 0, WINEVENT_INCONTEXT);
	watching = WatchThread() && windowHook;
}

CaptureGuard::~CaptureGuard() {
	if (messageHook) {
		UnhookWindowsHookEx(messageHook);
		messageHook = nullptr;
	}
	if (windowHook) {
		UnhookWinEvent(windowHook);
	}
	mainWindow = nullptr;
}

void CaptureGuard::PrepareMain(HWND hwnd) {
	mainWindow = hwnd;
	// 不透明のときも付けておく。ないと、隠して出し直した後に黒い四角で映ることがある
	SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
	SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);

	// 縮小表示のアイコンは、こちらが返す画像にする
	const BOOL on = TRUE;
	DwmSetWindowAttribute(hwnd, DWMWA_FORCE_ICONIC_REPRESENTATION, &on, sizeof(on));
	DwmSetWindowAttribute(hwnd, DWMWA_HAS_ICONIC_BITMAP, &on, sizeof(on));
}

bool CaptureGuard::Show(HWND hwnd, int command) {
	if (command != SW_HIDE) {
		// 見張れないと、メニューやファイルを開く画面が映る
		if (hiddenNow && !watching) {
			SetLastError(ERROR_HOOK_NOT_INSTALLED);
			return false;
		}
		if (!Apply(hwnd)) {
			return false;
		}
	}
	ShowWindow(hwnd, command);
	return true;
}

bool CaptureGuard::Hidden() const {
	return hiddenNow;
}

void CaptureGuard::SetHidden(bool value) {
	hiddenNow = value;
	EnumWindows(CoverOwn, 0);
}

void CaptureGuard::Expose(HWND hwnd) {
	hiddenNow = false;
	Check(hwnd);
}

std::optional<bool> CaptureGuard::Actual(HWND hwnd) {
	DWORD now = 0;
	if (!GetWindowDisplayAffinity(hwnd, &now)) {
		return std::nullopt;
	}
	return now == WDA_EXCLUDEFROMCAPTURE;
}

bool CaptureGuard::Verify(HWND hwnd) {
	// 隠れている窓には掛けない。次に出すときに掛かる
	if (IsWindowVisible(hwnd) && !Apply(hwnd)) {
		return false;
	}
	if (hiddenNow && !watching) {
		SetLastError(ERROR_HOOK_NOT_INSTALLED);
		return false;
	}
	return Actual(hwnd) == Hidden();
}

void CaptureGuard::Check(HWND hwnd) {
	if (IsWindowVisible(hwnd) && !Verify(hwnd)) {
		Report(hwnd, GetLastError());
	}
}

std::optional<LRESULT> CaptureGuard::HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_INITMENUPOPUP:
		// この時点ではまだメニューの窓がない。出た後に届くよう、投げておく
		PostMessageW(hwnd, CoverMenusMessage(), 0, 0);
		break;
	case WM_ENTERIDLE:
		if (wParam == MSGF_MENU) {
			CoverMenus();
		}
		break;
	case WM_WINDOWPOSCHANGED:
		if (IsIconic(hwnd)) {
			minimised = true;
		} else if (minimised) {
			minimised = false;
			Check(hwnd);
		}
		break;
	case WM_ACTIVATE:
	case WM_DISPLAYCHANGE:
	case WM_DPICHANGED:
		Check(hwnd);
		break;
	case WM_DWMSENDICONICTHUMBNAIL:
		if (const HBITMAP picture = IconPicture(hwnd, { HIWORD(lParam), LOWORD(lParam) })) {
			DwmSetIconicThumbnail(hwnd, picture, 0);
			DeleteObject(picture);
		}
		return 0;
	case WM_DWMSENDICONICLIVEPREVIEWBITMAP:
		if (const HBITMAP picture = IconPicture(hwnd, RestoredClientSize(hwnd))) {
			DwmSetIconicLivePreviewBitmap(hwnd, picture, nullptr, 0);
			DeleteObject(picture);
		}
		return 0;
	default:
		if (message == CoverMenusMessage()) {
			CoverMenus();
			return 0;
		}
	}
	return std::nullopt;
}

CaptureGuard::Seen CaptureGuard::Look(HWND hwnd) {
	RECT area = {};
	GetClientRect(hwnd, &area);
	RECT part = area;		// そのうち、画面に出ている所
	MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT *>(&part), 2);
	const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
	const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
	const RECT desktop = { left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN), top + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
	IntersectRect(&part, &part, &desktop);
	const LONG width = part.right - part.left;
	const LONG height = part.bottom - part.top;
	BYTE alpha = 255;
	GetLayeredWindowAttributes(hwnd, nullptr, &alpha, nullptr);
	SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);	// 半透明だと、後ろの色と混ざって、見分けられない
	constexpr uint32_t mark = 0xE6007A;
	if (const HDC window = GetDCEx(hwnd, nullptr, DCX_CACHE)) {		// 部品の上にも塗る
		SetDCBrushColor(window, RGB(mark >> 16, mark >> 8 & 0xFF, mark & 0xFF));
		FillRect(window, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
		ReleaseDC(hwnd, window);
	}
	GdiFlush();
	DwmFlush();
	MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, 0);		// 画面に出るまで待つ。この間、メッセージは配らない

	BITMAPINFO info = {};
	info.bmiHeader = { sizeof info.bmiHeader, width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0 };
	const HDC screen = GetDC(nullptr);
	const HDC memory = CreateCompatibleDC(screen);
	void *bits = nullptr;
	const HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	const HGDIOBJ before = SelectObject(memory, bitmap);
	BitBlt(memory, 0, 0, width, height, screen, part.left, part.top, SRCCOPY | CAPTUREBLT);
	GdiFlush();
	size_t marked = 0;
	size_t black = 0;
	const size_t total = bits ? static_cast<size_t>(width) * static_cast<size_t>(height) : 0;
	for (size_t i = 0; i < total; i++) {
		const uint32_t color = static_cast<const uint32_t *>(bits)[i] & 0xFFFFFF;
		marked += color == mark;
		black += color == 0;
	}
	SelectObject(memory, before);
	DeleteObject(bitmap);
	DeleteDC(memory);
	ReleaseDC(nullptr, screen);
	SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
	RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
	return marked > 0 ? Seen::Shown : black == total ? Seen::Black : Seen::Hidden;
}

UINT CaptureGuard::FailedMessage() {
	static const UINT message = RegisterWindowMessageW(L"Chamemoleon.CaptureGuardFailed");
	return message;
}
