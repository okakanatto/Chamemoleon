#include "Notice.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr UINT_PTR hideTimer = 1;
constexpr UINT shownTime = 4000;

constexpr float left = 12;
constexpr float side = 6;			// 右の余白
constexpr float row = Notice::height - 1;	// 下端の線を除いた、1行の高さ
constexpr float buttonHeight = 22;
constexpr float gap = 6;
constexpr float unlimited = 100000;		// 1段に並べるときの幅

}

Notice::Notice(HWND parent, const Painter &source, bool stays) : Part(parent, source), lasting(stays) {
}

void Notice::SetArea(const RECT &newArea) {
	area = newArea;
	Arrange();
}

void Notice::Show(std::wstring newText, std::vector<std::wstring> newButtons, std::function<void(size_t)> newAction) {
	if (!Window()) {
		return;		// 窓のないタイマーは、止める人がいない
	}
	text = std::move(newText);
	tip = false;
	buttons = std::move(newButtons);
	onButton = std::move(newAction);
	if (buttons.empty()) {
		SetTimer(Window(), hideTimer, shownTime, nullptr);
	} else {
		KillTimer(Window(), hideTimer);
	}
	Arrange();
}

void Notice::Hide() {
	if (Window()) {
		KillTimer(Window(), hideTimer);
	}
	text.clear();
	buttons.clear();
	onButton = nullptr;
	Arrange();
}

void Notice::Dismiss() {
	if (buttons.empty()) {
		Hide();
	}
}

void Notice::Warn(std::wstring newText) {
	warning = std::move(newText);
	if (warning.empty()) {
		Arrange();
	} else {
		Hide();
	}
}

void Notice::Tip(std::wstring newText) {
	if (!warning.empty() || (!text.empty() && !tip)) {
		return;
	}
	text = std::move(newText);
	tip = true;
	Arrange();
}

void Notice::Arrange() {
	if (!Window()) {
		return;
	}
	if (Shown().empty() || IsRectEmpty(&area)) {
		Place({});
		return;
	}
	const float width = Unscale(Window(), area.right - area.left);
	const float room = Unscale(Window(), area.bottom - area.top) - 1;
	const float buttonTop = (row - buttonHeight) / 2;
	const float close = width - side - buttonHeight;		// × の左端
	const float right = Closable() ? close - gap : width - side;

	// 1行に収まらなければ、ボタンを次の段へ送り、それでも収まらない文は折り返す
	const float textWidth = painter.Width(Shown());
	const float textHeight = painter.Height(Shown(), right - left);
	const float textRow = std::max(row, textHeight + 8);
	float bottom = textRow;
	buttonAreas = painter.Buttons(buttons, { left + textWidth + gap, buttonTop, unlimited, 0 }, buttonHeight, gap);
	if (!buttons.empty() && buttonAreas.back().right > right) {
		buttonAreas = painter.Buttons(buttons, { left, textRow, width - side, 0 }, buttonHeight, gap);
		bottom = buttonAreas.back().bottom + buttonTop * 2;
	}
	const float textTop = (textRow - textHeight) / 2;
	textArea = { left, textTop, right, textTop + textHeight };

	// 高さが足りなければ、文を切り、ボタンは必ず下端に出す
	if (const float over = bottom - room; over > 0) {
		bottom = room;
		for (D2D1_RECT_F &each : buttonAreas) {
			each.top -= over;
			each.bottom -= over;
		}
		textArea.bottom -= over;
	}
	if (Closable()) {
		buttonAreas.push_back({ close, buttonTop, close + buttonHeight, buttonTop + buttonHeight });
	}
	const int pixels = Scale(Window(), static_cast<int>(std::ceil(bottom)) + 1);
	Place({ area.left, area.top, area.right, std::min<LONG>(area.top + pixels, area.bottom) });
	Redraw();
}

void Notice::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.panel);
	canvas.BottomLine(colors.track);
	canvas.Paragraph(Shown(), textArea, text.empty() ? colors.caution : colors.text);
	for (size_t i = 0; i < buttons.size(); i++) {
		canvas.Button(buttons[i], buttonAreas[i], false);
	}
	if (Closable()) {
		canvas.Button(Icon::Close, buttonAreas.back(), false, Look::Flat);
	}
}

LRESULT Notice::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_DPICHANGED_AFTERPARENT:
		Arrange();
		return 0;
	case WM_TIMER:
		Hide();
		return 0;
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
		if (const auto button = Click(message, lParam, buttonAreas)) {
			const bool chosen = *button < buttons.size();
			const auto action = onButton;
			if (!lasting) {
				Hide();
			}
			if (chosen && action) {
				action(*button);
			}
		}
		return 0;
	}
	return Part::Handle(message, wParam, lParam);
}
