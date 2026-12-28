#include "Input.hpp"

#include "Editor.hpp"
#include "Paint.hpp"

#include <Scintilla.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <utility>

namespace {

constexpr int fontSize = 14;		// 96dpiでの画素。BIZ UDゴシックは、13だと「-」が消えかける
constexpr double lineHeight = 1.4;	// 文字の大きさに対する割合

}

Input::Input(HWND parent, size_t limit) : digits(limit) {
	hwnd = CreateWindowExW(0, L"Scintilla", nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, nullptr, nullptr, nullptr);
	if (!hwnd) {
		return;
	}
	RevokeDragDrop(hwnd);	// 落とされたファイルは、本体が受け取る
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Procedure)));

	SetUpEditor(hwnd);
	Send(SCI_SETMODEVENTMASK, SC_MOD_INSERTCHECK | SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT);
	Send(SCI_SETMARGINS, 0);
	Send(SCI_SETMARGINLEFT, 0, 0);
	Send(SCI_SETMARGINRIGHT, 0, 0);
	Send(SCI_SETHSCROLLBAR, FALSE);
	Send(SCI_SETVSCROLLBAR, FALSE);
	Send(SCI_CLEARCMDKEY, SCK_INSERT);		// 上書き入力
	Send(SCI_HIDESELECTION, TRUE);
	ApplyStyle();
}

Input::~Input() {
	if (hwnd) {
		DestroyWindow(hwnd);
	}
}

LRESULT Input::Send(UINT message, WPARAM wParam, LPARAM lParam) const {
	return hwnd ? SendMessageW(hwnd, message, wParam, lParam) : 0;
}

void Input::ApplyStyle() {
	static const BodyFont font = FindFont({});
	Send(SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(font.family.c_str()));
	Send(SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT, fontSize * SC_FONT_SIZE_MULTIPLIER * 72 / 96);
	Send(SCI_STYLESETFORE, STYLE_DEFAULT, Bgr(colors.text));
	Send(SCI_STYLESETBACK, STYLE_DEFAULT, Bgr(colors.body));
	Send(SCI_STYLECLEARALL);
	ColorEditor(hwnd);

	Send(SCI_SETEXTRAASCENT, 0);
	Send(SCI_SETEXTRADESCENT, 0);
	const int height = static_cast<int>(std::lround(fontSize * lineHeight * GetDpiForWindow(hwnd) / 96));
	const int extra = std::max(height - static_cast<int>(Send(SCI_TEXTHEIGHT, 0)), 0);
	Send(SCI_SETEXTRAASCENT, extra / 2);
	Send(SCI_SETEXTRADESCENT, extra - extra / 2);
}

void Input::Place(const RECT &newArea) {
	area = newArea;
	if (IsRectEmpty(&area)) {
		ShowWindow(hwnd, SW_HIDE);
		return;
	}
	const LONG height = std::min(static_cast<LONG>(Send(SCI_TEXTHEIGHT, 0)), area.bottom - area.top);
	SetWindowPos(hwnd, nullptr, area.left, (area.top + area.bottom - height) / 2, area.right - area.left, height,
		SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	Reveal();
}

void Input::Reveal() {
	Send(SCI_SCROLLCARET);
	RECT client = {};
	GetClientRect(hwnd, &client);
	const LRESULT offset = Send(SCI_GETXOFFSET);
	const LRESULT end = Send(SCI_POINTXFROMPOSITION, 0, Send(SCI_GETLENGTH)) + offset + 2;		// 文字の右端に、カーソルの幅を足す
	const LRESULT limit = std::max<LRESULT>(end - client.right, 0);
	if (offset > limit) {
		Send(SCI_SETXOFFSET, static_cast<WPARAM>(limit));
	}
}

std::string Input::Text() const {
	std::string text(static_cast<size_t>(Send(SCI_GETLENGTH)), '\0');
	Send(SCI_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));	// 終わりのNULは、文字列の終わりに重なる
	return text;
}

void Input::SetText(std::string_view text) {
	depth++;
	Settle();
	Send(SCI_CLEARALL);
	Send(SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
	Send(SCI_EMPTYUNDOBUFFER);
	Send(SCI_DOCUMENTEND);
	Reveal();
	changed = false;
	depth--;
}

void Input::SelectAll() {
	Send(SCI_SELECTALL);
	Send(SCI_SCROLLCARET);
}

void Input::Settle() {
	if (composing) {
		SettleEditor(hwnd);
	}
}

bool Input::Focused() const {
	return hwnd && GetFocus() == hwnd;
}

void Input::Notify(const SCNotification &notification) {
	switch (notification.nmhdr.code) {
	case SCN_MODIFIED:
		if (notification.modificationType & SC_MOD_INSERTCHECK) {
			// 打つ、貼り付ける、音声や手書きで入れるなど、どこから来ても、改行と、数字の欄での数字でないものは入れない
			const std::string_view text(notification.text, static_cast<size_t>(notification.length));
			const size_t end = digits > 0 ? std::min(text.find_first_not_of("0123456789"), digits - Text().size()) : text.find_first_of("\r\n");
			if (end < text.size()) {
				Send(SCI_CHANGEINSERTION, end, reinterpret_cast<LPARAM>(text.data()));
			}
		} else {
			changed = true;
		}
		break;
	case SCN_FOCUSIN:
	case SCN_FOCUSOUT:
		Send(SCI_HIDESELECTION, notification.nmhdr.code == SCN_FOCUSOUT);
		if (onFocus) {
			onFocus();
		}
		break;
	}
}

LRESULT CALLBACK Input::Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	Input &input = *reinterpret_cast<Input *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	input.depth++;
	const LRESULT result = input.Handle(message, wParam, lParam);
	input.depth--;
	// 選んだ所への上書きのように、1回で何度も変わることがある。まとめて1回だけ知らせる
	if (input.depth == 0 && input.changed && !input.composing) {
		input.changed = false;
		input.Reveal();
		if (input.onChange) {
			input.onChange();
		}
	}
	return result;
}

LRESULT Input::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	const auto pass = [&] { return CallEditor(original, hwnd, message, wParam, lParam); };
	switch (message) {
	case WM_KEYDOWN: {
		const bool ctrl = GetKeyState(VK_CONTROL) < 0;
		const bool shift = GetKeyState(VK_SHIFT) < 0;
		if (ctrl ? wParam == 'V' && !shift : wParam == VK_INSERT && shift) {
			Paste();
			return 0;
		}
		if (!ctrl && wParam != VK_PROCESSKEY && onKey && onKey(wParam, lParam)) {
			return 0;
		}
		if (wParam == VK_RETURN || wParam == VK_TAB) {
			return 0;
		}
		break;
	}
	case WM_CHAR:
		if (wParam < L' ' || wParam == 0x7F) {
			return 0;		// 目に見えない制御文字
		}
		break;
	case WM_PASTE:
	case SCI_PASTE:
		Paste();
		return 0;
	case WM_IME_STARTCOMPOSITION:
		composing = true;
		break;
	case WM_IME_ENDCOMPOSITION:
		composing = false;
		break;
	case WM_MOUSEWHEEL:
		return SendMessageW(GetParent(hwnd), message, wParam, lParam);		// 文字サイズを変えるのは、本文だけ
	case WM_CONTEXTMENU:
		return 0;
	case WM_MOUSEACTIVATE:
		return SendMessageW(GetAncestor(hwnd, GA_ROOT), message, wParam, lParam);		// 親の部品に渡すと、本体を手前に出さないことがある
	case WM_SYSCOLORCHANGE:
	case WM_DPICHANGED_AFTERPARENT: {
		const LRESULT result = pass();
		ApplyStyle();
		Place(area);
		return result;
	}
	case WM_NCDESTROY: {
		const LRESULT result = pass();
		hwnd = nullptr;
		return result;
	}
	}
	return pass();
}

// Scintillaの貼り付けは、矩形で写したものを行ごとに分けて入れる。文字だけを取り出し、最初の行を入れる
void Input::Paste() {
	for (int attempt = 0; !OpenClipboard(hwnd); attempt++) {
		if (attempt == 5) {
			return;		// ほかのソフトが使い続けている
		}
		Sleep(10);
	}
	std::string text;
	if (const HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
		if (const auto source = static_cast<const wchar_t *>(GlobalLock(data))) {
			const std::wstring_view all(source, wcsnlen(source, GlobalSize(data) / sizeof(wchar_t)));
			text = Utf8(all.substr(0, all.find_first_of(L"\r\n")));
			GlobalUnlock(data);
		}
	}
	CloseClipboard();
	if (!text.empty()) {
		Send(SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(text.c_str()));
	}
}
