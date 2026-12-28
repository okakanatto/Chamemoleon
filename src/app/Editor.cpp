#include "Editor.hpp"

#include "Candidates.hpp"

#include <Scintilla.h>
#include <dwrite.h>
#include <imm.h>
#include <wrl/client.h>

#include <cstring>

using Microsoft::WRL::ComPtr;

std::string Utf8(std::wstring_view text) {
	const int length = static_cast<int>(text.size());
	std::string bytes(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr)), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.data(), length, bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
	return bytes;
}

std::wstring Wide(std::string_view text) {
	const int length = static_cast<int>(text.size());
	std::wstring wide(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0)), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.data(), length, wide.data(), static_cast<int>(wide.size()));
	return wide;
}

BodyFont FindFont(const std::string &face) {
	ComPtr<IDWriteFactory> factory;
	ComPtr<IDWriteGdiInterop> gdi;
	if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(factory.GetAddressOf())))
		|| FAILED(factory->GetGdiInterop(gdi.GetAddressOf()))) {
		return {};
	}
	// Windowsの言語によって、日本語と英語の名前の、どちらかでしか見つからないことがある
	for (const std::wstring &name : { Wide(face), std::wstring(L"BIZ UDゴシック"), std::wstring(L"BIZ UDGothic"), std::wstring(L"ＭＳ ゴシック") }) {
		LOGFONTW wanted = {};
		wanted.lfWeight = FW_NORMAL;
		wanted.lfCharSet = DEFAULT_CHARSET;
		lstrcpynW(wanted.lfFaceName, name.c_str(), LF_FACESIZE);
		ComPtr<IDWriteFont> font;
		ComPtr<IDWriteFontFamily> family;
		ComPtr<IDWriteLocalizedStrings> names;
		UINT32 length = 0;
		if (name.empty() || FAILED(gdi->CreateFontFromLOGFONT(&wanted, font.GetAddressOf())) || FAILED(font->GetFontFamily(family.GetAddressOf()))
			|| FAILED(family->GetFamilyNames(names.GetAddressOf())) || FAILED(names->GetStringLength(0, &length))) {
			continue;
		}
		std::wstring found(length + 1, L'\0');
		if (SUCCEEDED(names->GetString(0, found.data(), length + 1))) {
			found.pop_back();
			return { Utf8(found), font->GetWeight() };
		}
	}
	return {};
}

void SetUpEditor(HWND hwnd) {
	const auto send = [hwnd](UINT message, WPARAM wParam = 0, LPARAM lParam = 0) { SendMessageW(hwnd, message, wParam, lParam); };
	send(SCI_SETCOMMANDEVENTS, FALSE);	// 本体の命令と紛れる WM_COMMAND を送らせない
	send(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DIRECTWRITE);
	send(SCI_SETBUFFEREDDRAW, FALSE);	// 二重に描かない
	send(SCI_SETIMEINTERACTION, SC_IME_INLINE);
	send(SCI_USEPOPUP, SC_POPUP_NEVER);
	send(SCI_SETDRAGDROPENABLED, FALSE);

	// 使わないキーを止める。小文字にする、行を消すなど、押し間違えると本文が変わるものが、最初から入っている
	constexpr int ctrl = SCMOD_CTRL << 16;
	constexpr int ctrlShift = (SCMOD_CTRL | SCMOD_SHIFT) << 16;
	for (int key = 'A'; key <= 'Z'; key++) {
		if (!std::strchr("ACVXYZ", key)) {
			send(SCI_CLEARCMDKEY, key | ctrl);
		}
		send(SCI_CLEARCMDKEY, key | ctrlShift);
	}
	send(SCI_ASSIGNCMDKEY, 'Z' | ctrlShift, SCI_REDO);
	for (const int key : { SCK_ADD, SCK_SUBTRACT, SCK_DIVIDE }) {	// Scintillaの拡大。文字サイズは自前で変える
		send(SCI_CLEARCMDKEY, key | ctrl);
	}
}

void ColorEditor(HWND hwnd) {
	constexpr LPARAM opaque = 0xFF000000;
	for (const int element : { SC_ELEMENT_SELECTION_BACK, SC_ELEMENT_SELECTION_ADDITIONAL_BACK, SC_ELEMENT_SELECTION_SECONDARY_BACK,
			SC_ELEMENT_SELECTION_INACTIVE_BACK, SC_ELEMENT_SELECTION_INACTIVE_ADDITIONAL_BACK }) {
		SendMessageW(hwnd, SCI_SETELEMENTCOLOUR, static_cast<WPARAM>(element), opaque | Bgr(colors.selection));
	}
	SendMessageW(hwnd, SCI_SETCARETFORE, Bgr(colors.text), 0);
	static bool themed = false;
	if (dark || themed) {
		themed = true;
		// 明るい配色では要らないので、使うときに読み込む
		static const HMODULE library = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		static const auto setTheme = library ? reinterpret_cast<HRESULT(WINAPI *)(HWND, LPCWSTR, LPCWSTR)>(reinterpret_cast<void *>(GetProcAddress(library, "SetWindowTheme"))) : nullptr;
		if (setTheme) {
			setTheme(hwnd, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
		}
	}
}

LRESULT CallEditor(WNDPROC original, HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
	const bool conversion = message == WM_IME_SETCONTEXT || message == WM_IME_NOTIFY || message == WM_IME_COMPOSITION || message == WM_IME_ENDCOMPOSITION || message == WM_KILLFOCUS;
	Candidates *const candidates = conversion ? Candidates::Of(hwnd) : nullptr;
	if (candidates && candidates->Take(hwnd, message, wParam, lParam)) {
		return 0;
	}
	const LRESULT result = CallWindowProcW(original, hwnd, message, wParam, lParam);
	if (candidates && message == WM_IME_COMPOSITION) {
		candidates->Follow();
	}
	return result;
}

void SettleEditor(HWND hwnd) {
	if (const HIMC context = ImmGetContext(hwnd)) {
		ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
		ImmReleaseContext(hwnd, context);
	}
}
