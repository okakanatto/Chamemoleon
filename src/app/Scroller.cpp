#include "Scroller.hpp"

#include <Scintilla.h>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace {

constexpr UINT shiftMessage = WM_APP + 0x3C0;	// 本文を、1行に満たない画素だけずらす。Scintillaに足したもの
constexpr UINT interval = 10;					// ミリ秒。進む量は時計で測るので、多少遅れてもよい
constexpr int writing = SC_MOD_BEFOREINSERT | SC_MOD_BEFOREDELETE;

double Now() {
	LARGE_INTEGER count = {};
	LARGE_INTEGER frequency = {};
	QueryPerformanceCounter(&count);
	QueryPerformanceFrequency(&frequency);
	return static_cast<double>(count.QuadPart) / static_cast<double>(frequency.QuadPart);
}

// 空白と改行を除いた文字の数
double Letters(std::string_view text) {
	size_t count = 0;
	for (size_t i = 0; i < text.size(); i++) {
		const auto byte = static_cast<unsigned char>(text[i]);
		if (byte == 0xE3 && text.compare(i, 3, "\xE3\x80\x80") == 0) {
			i += 2;		// 全角空白
		} else if (byte > ' ' && (byte & 0xC0) != 0x80) {
			count++;
		}
	}
	return static_cast<double>(count);
}

}

Scroller::Scroller(HWND parent, const Painter &source) : Part(parent, source) {}

void Scroller::SetArea(const RECT &value) {
	area = value;
	Place(running ? area : RECT{});
	if (running) {
		Follow();
		Apply();
	}
}

void Scroller::Start(Document &value) {
	Stop();
	const bool known = std::exchange(document, &value) == &value;
	document->Send(SCI_SETENDATLASTLINE, FALSE);	// 最後の行も、読む所まで上げられるように
	document->Send(SCI_SETMODEVENTMASK, static_cast<WPARAM>(document->Send(SCI_GETMODEVENTMASK) | writing));
	const auto body = reinterpret_cast<const char *>(document->Send(SCI_GETCHARACTERPOINTER));
	letters = body ? Letters({ body, static_cast<size_t>(document->Send(SCI_GETLENGTH)) }) : 0;
	const int top = Top();
	if (std::exchange(finished, false) && known && top == first) {
		scroll.Jump(0);
	} else if (known && Stays()) {
		scroll = { static_cast<double>(top), Row(line, part) };
	} else {
		scroll.Jump(top);
	}
	running = true;
	Apply();
	SetArea(area);
	time = Now();
	SetTimer(Window(), 1, interval, nullptr);
}

void Scroller::Stop() {
	if (!std::exchange(running, false)) {
		return;
	}
	KillTimer(Window(), 1);
	document->Send(SCI_SETMODEVENTMASK, static_cast<WPARAM>(document->Send(SCI_GETMODEVENTMASK) & ~writing));
	Follow();
	scroll.Settle(Visible());
	Apply();
	Place({});
	if (onStop) {
		onStop();
	}
}

void Scroller::Forget() {
	Stop();
	document = nullptr;
}

int Scroller::Line() const {
	return running || (document && Stays()) ? line : -1;
}

void Scroller::Jump(int to) {
	if (running) {
		scroll.Jump(Row(to, 0));
		Apply();
	}
}

void Scroller::Notify(const SCNotification &notification) {
	if (running && notification.nmhdr.hwndFrom == document->Window() && notification.nmhdr.code == SCN_MODIFIED && (notification.modificationType & writing)) {
		Stop();
	}
}

void Scroller::Tick() {
	Follow();
	const double now = Now();
	const double rows = Rows();
	const bool more = scroll.Step(now - std::exchange(time, now), AutoScroll::LinesPerMinute(speed, letters, rows), Visible(), rows);
	Apply();
	if (!more) {
		Stop();
		finished = true;
	}
}

void Scroller::Follow() {
	if (const double moved = Row(line, part) - scroll.read; std::abs(moved) > 0.001) {
		// 幅か文字サイズが変わり、折り返しが変わった。読んでいた所を、窓の中の同じ高さに保つ
		scroll.top = std::max(scroll.top + moved, 0.0);
		scroll.read += moved;
	} else if (const int top = Top(); top != first) {
		scroll.Scrolled(top, Visible());	// 利用者が動かした
	}
}

void Scroller::Apply() {
	const auto send = [this](UINT message, int wParam = 0) { return static_cast<int>(document->Send(message, static_cast<WPARAM>(wParam))); };
	if (scroll.FirstLine() != Top()) {
		send(SCI_SETFIRSTVISIBLELINE, scroll.FirstLine());
	}
	first = Top();
	const int height = send(SCI_TEXTHEIGHT);
	if (const int next = scroll.Offset(height); next != shift) {
		shift = next;
		send(shiftMessage, shift);
	}
	if (const int next = static_cast<int>(std::lround((scroll.read - scroll.top + 0.5) * height)); next != mark) {
		mark = next;
		Redraw();
	}
	line = std::min(send(SCI_DOCLINEFROMVISIBLE, static_cast<int>(scroll.read)), send(SCI_GETLINECOUNT) - 1);
	part = (scroll.read - Row(line, 0)) / std::max(Row(line, 1) - Row(line, 0), 1.0);
}

int Scroller::Top() const {
	return static_cast<int>(document->Send(SCI_GETFIRSTVISIBLELINE));
}

bool Scroller::Stays() const {
	const double below = Row(line, part) - Top();
	return below >= 0 && below <= Visible() / 3 + 0.5;		// 0.5は、行にそろえて止めた分
}

double Scroller::Visible() const {
	RECT client = {};
	GetClientRect(document->Window(), &client);
	return static_cast<double>(client.bottom) / static_cast<double>(std::max<LRESULT>(document->Send(SCI_TEXTHEIGHT), 1));
}

double Scroller::Rows() const {
	return Row(static_cast<int>(document->Send(SCI_GETLINECOUNT)), 0);
}

double Scroller::Row(int at, double inside) const {
	const auto row = [this](int each) { return static_cast<double>(document->Send(SCI_VISIBLEFROMDOCLINE, static_cast<WPARAM>(each))); };
	return row(at) + inside * (row(at + 1) - row(at));		// 最後の行の次は、総数になる
}

void Scroller::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.body);
	canvas.Draw(Icon::Play, { -4, Unscale(Window(), mark) - 8 }, colors.text);
}

LRESULT Scroller::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	if (message == WM_TIMER) {
		if (running) {
			Tick();
		}
		return 0;
	}
	return Part::Handle(message, wParam, lParam);
}
