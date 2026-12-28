#include "Candidates.hpp"

#include "Editor.hpp"

#include <Scintilla.h>
#include <imm.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

namespace {

constexpr wchar_t propertyName[] = L"Chamemoleon.Candidates";
constexpr wchar_t originalName[] = L"Chamemoleon.Original";	// 標準の入力欄の、元の窓手続き
constexpr int target = INDICATOR_IME + 1;	// Scintillaが、変換している文節に付ける印
constexpr size_t longest = 20;				// 1ページに出す数の上限
constexpr float zoom = 1.25f;				// ほかの部品より大きく描く。漢字の細かい違いが分かるように。下の値は、大きくする前のもの
constexpr float row = 18;
constexpr float footer = 18;
constexpr float side = 8;
constexpr float number = 16;				// 番号の列の幅

bool Is(HWND window, std::wstring_view kind) {
	wchar_t name[16] = L"";
	GetClassNameW(window, name, static_cast<int>(std::size(name)));
	return name == kind;
}

// ファイルを開く画面の検索の欄。一覧が変わったことは知らされるが、出たこと、消えたこと、変換中の文字の状態は、知らされない
bool IsSearch(HWND editor) {
	return Is(editor, L"DirectUIHWND");
}

// 標準の画面の入力欄
bool IsPlain(HWND editor) {
	return Is(editor, L"Edit") || IsSearch(editor);
}

// 一覧を添える所。変換している文節の先頭。なければカーソル
struct Spot {
	bool chosen = false;	// 変換している文節がある
	POINT at = {};			// その行の上端
	LONG height = 0;
};

Spot Find(HWND editor) {
	Spot spot;
	if (IsPlain(editor)) {
		// 1行しかないので、横はカーソルに、縦は欄に合わせる
		GetCaretPos(&spot.at);
		RECT client = {};
		GetClientRect(editor, &client);
		spot.at.y = 0;
		spot.height = client.bottom;
		if (const HIMC context = ImmGetContext(editor)) {
			char marks[256];		// 変換中の1文字ごとの状態
			const LONG size = ImmGetCompositionStringW(context, GCS_COMPATTR, marks, sizeof marks);
			spot.chosen = std::any_of(marks, marks + std::max(size, 0L), [](char each) { return each == ATTR_TARGET_CONVERTED || each == ATTR_TARGET_NOTCONVERTED; });
			ImmReleaseContext(editor, context);
		}
		return spot;
	}
	const auto send = [editor](UINT message, WPARAM wParam = 0, LPARAM lParam = 0) { return SendMessageW(editor, message, wParam, lParam); };
	const LRESULT caret = send(SCI_GETCURRENTPOS);
	const LRESULT line = send(SCI_POSITIONFROMLINE, static_cast<WPARAM>(send(SCI_LINEFROMPOSITION, static_cast<WPARAM>(caret))));
	const LRESULT clause = send(SCI_INDICATORVALUEAT, target, line) ? line : send(SCI_INDICATOREND, target, line);
	spot.chosen = send(SCI_INDICATORVALUEAT, target, clause) != 0;
	const LRESULT position = spot.chosen ? clause : caret;
	spot.at = { static_cast<LONG>(send(SCI_POINTXFROMPOSITION, 0, position)), static_cast<LONG>(send(SCI_POINTYFROMPOSITION, 0, position)) };
	spot.height = static_cast<LONG>(send(SCI_TEXTHEIGHT));
	return spot;
}

// 変わった一覧の、選んでいるもののあるページ。読めなければ空
Candidates::Page Read(HWND editor, DWORD list) {
	Candidates::Page page;
	const HIMC context = ImmGetContext(editor);
	const DWORD bytes = context ? ImmGetCandidateListW(context, list, nullptr, 0) : 0;
	std::vector<DWORD> buffer(bytes / sizeof(DWORD) + 1);
	const auto &found = *reinterpret_cast<const CANDIDATELIST *>(buffer.data());
	if (bytes >= sizeof(CANDIDATELIST) && ImmGetCandidateListW(context, list, reinterpret_cast<CANDIDATELIST *>(buffer.data()), bytes)) {
		page.total = std::min<size_t>(found.dwCount, (bytes - offsetof(CANDIDATELIST, dwOffset)) / sizeof(DWORD));
		const size_t size = found.dwPageSize ? found.dwPageSize : 9;
		const size_t now = std::min<size_t>(found.dwSelection, page.total ? page.total - 1 : 0);
		page.first = found.dwPageStart;
		if (now < page.first || now >= page.first + size) {
			page.first = now / size * size;
		}
		page.selected = now - page.first;
		for (size_t i = page.first; i < std::min({ page.total, page.first + size, page.first + longest }); i++) {
			// 0で終わる文字。壊れていても、読む範囲の外へ出ない
			const auto *const text = reinterpret_cast<const wchar_t *>(buffer.data());
			const wchar_t *const end = text + bytes / sizeof(wchar_t);
			const wchar_t *const start = std::min(text + found.dwOffset[i] / sizeof(wchar_t), end);
			page.items.emplace_back(start, std::find(start, end, L'\0'));
		}
	}
	if (context) {
		ImmReleaseContext(editor, context);
	}
	return page;
}

LRESULT CALLBACK PlainProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	const auto original = reinterpret_cast<WNDPROC>(GetPropW(window, originalName));
	if (message == WM_NCDESTROY) {
		RemovePropW(window, originalName);
	}
	return CallEditor(original, window, message, wParam, lParam);
}

}

Candidates::Candidates(HWND parent, const Painter &source) : Part(parent, source) {
	SetPropW(parent, propertyName, this);
}

Candidates::~Candidates() {
	if (Window()) {
		RemovePropW(GetParent(Window()), propertyName);
	}
}

Candidates *Candidates::Of(HWND editor) {
	return static_cast<Candidates *>(GetPropW(GetAncestor(editor, GA_ROOT), propertyName));
}

bool Candidates::Take(HWND window, UINT message, WPARAM wParam, LPARAM &lParam) {
	switch (message) {
	case WM_IME_SETCONTEXT:
		if (!standard) {
			lParam &= ~static_cast<LPARAM>(ISC_SHOWUIALLCANDIDATEWINDOW);		// 標準の一覧を出させない
		}
		return false;
	case WM_IME_NOTIFY:
		if (standard) {
			return false;
		}
		if (wParam == IMN_OPENCANDIDATE || wParam == IMN_CHANGECANDIDATE) {
			Page found = Read(window, lParam ? static_cast<DWORD>(std::countr_zero(static_cast<DWORD>(lParam))) : 0);	// lParam は、一覧の番号をビットで表したもの
			readable |= !found.items.empty();
			blind |= found.items.empty() && Find(window).chosen;
			Show(window, std::move(found));
			return true;
		}
		if (wParam == IMN_CLOSECANDIDATE) {
			Show(window, {});
			return true;
		}
		return false;
	case WM_IME_ENDCOMPOSITION:
	case WM_KILLFOCUS:
		Show(window, {});
		if (blind && !readable && !standard) {
			// 変換が終わるまで、一度も読めなかった。相手に映ることより、候補が見えず、選べないことのほうが困る
			standard = true;
			DefWindowProcW(window, WM_IME_SETCONTEXT, TRUE, ISC_SHOWUIALLCANDIDATEWINDOW);
			if (onGiveUp) {
				onGiveUp();
			}
		}
		return false;
	}
	return false;
}

void Candidates::Follow() {
	if (!page.items.empty()) {
		Show(editor, page);
	}
}

// 検索の欄にいる間だけ、時計が動く
LRESULT Candidates::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	if (message != WM_TIMER) {
		return Part::Handle(message, wParam, lParam);
	}
	const HWND field = GetFocus();
	if (standard || !IsSearch(field)) {
		KillTimer(Window(), wParam);
	} else if (Page found = Read(field, 0); found != page) {
		Show(field, std::move(found));
	}
	return 0;
}

void Candidates::Show(HWND window, Page value) {
	editor = window;
	const size_t before = std::exchange(page, std::move(value)).total;
	if (page.items.empty()) {
		Place({});
		return;
	}
	auto [found, at, line] = Find(editor);
	// 検索の欄では、2つ目から後を選んだら、変換しているとみなす。同じ一覧の1つ目へ戻っても、そのまま
	chosen = found || (IsSearch(editor) && (page.first + page.selected > 0 || (chosen && page.total == before)));
	MapWindowPoints(editor, GetParent(Window()), &at, 1);

	RECT room = {};
	GetClientRect(GetParent(Window()), &room);
	const auto pixels = [this](float length) { return static_cast<LONG>(std::ceil(length * zoom * static_cast<float>(GetDpiForWindow(Window())) / 96)); };
	const LONG below = room.bottom - at.y - line;
	const bool under = below >= pixels(row * static_cast<float>(page.items.size()) + footer) || below >= at.y;
	// 入りきらなければ、選んでいるものが見えるように、一部だけを出す
	rows = std::clamp<size_t>(static_cast<size_t>(std::max(under ? below - pixels(footer) : at.y - pixels(footer), 0L) / pixels(row)), 1, page.items.size());
	from = page.selected / rows * rows;
	float width = 0;
	for (const std::wstring &each : page.items) {
		width = std::max(width, painter.Width(each));
	}
	const LONG wide = std::min(pixels(number + width + side * 2), room.right);
	const LONG high = pixels(row * static_cast<float>(rows) + footer);
	const LONG left = std::clamp(at.x - pixels(number + side), 0L, room.right - wide);
	const LONG top = under ? at.y + line : std::max(at.y - high, 0L);
	SetWindowPos(Window(), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);		// 標準の画面では、ほかの部品が手前に来ている
	Place({ left, top, left + wide, top + high });
	Redraw();
}

void Candidates::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.button);
	canvas.Zoom(zoom);
	const float right = size.width / zoom;
	for (size_t i = from; i < std::min(from + rows, page.items.size()); i++) {
		const float top = row * static_cast<float>(i - from);
		if (chosen && i == page.selected) {
			canvas.Fill({ 0, top, right, top + row }, colors.selection);
		}
		canvas.Text(std::to_wstring(i + 1), { side, top, side + number, top + row }, colors.subText);
		canvas.Text(page.items[i], { side + number, top, right - side, top + row }, colors.text);
	}
	const float top = row * static_cast<float>(rows);
	canvas.Text((chosen ? std::to_wstring(page.first + page.selected + 1) : L"–") + L"/" + std::to_wstring(page.total), { side, top, right - side, top + footer }, colors.subText, DWRITE_TEXT_ALIGNMENT_TRAILING);
	canvas.Zoom(1);
	canvas.Frame({ 0, 0, size.width, size.height }, colors.track);
}

DialogCandidates::DialogCandidates(const Candidates &source) : body(source) {
	now = this;
	hook = SetWindowsHookExW(WH_CBT, Watch, nullptr, GetCurrentThreadId());
}

DialogCandidates::~DialogCandidates() {
	UnhookWindowsHookEx(hook);
	now = nullptr;
}

LRESULT CALLBACK DialogCandidates::Watch(int code, WPARAM wParam, LPARAM lParam) {
	if (const HWND editor = reinterpret_cast<HWND>(wParam); code == HCBT_SETFOCUS && IsPlain(editor)) {
		if (!Candidates::Of(editor)) {
			now->list = std::make_unique<Candidates>(GetAncestor(editor, GA_ROOT), now->body.painter);
			now->list->standard = now->body.standard;
			now->list->onGiveUp = now->body.onGiveUp;
		}
		if (!GetPropW(editor, originalName)) {
			SetPropW(editor, originalName, reinterpret_cast<HANDLE>(SetWindowLongPtrW(editor, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(PlainProcedure))));
		}
		if (IsSearch(editor)) {
			SetTimer(Candidates::Of(editor)->Window(), 1, 50, nullptr);		// 知らされないので、見に行く
		}
	}
	return CallNextHookEx(nullptr, code, wParam, lParam);
}
