#include "Sheet.hpp"

#include <imm.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr float side = 10;			// 左右の余白
constexpr float edge = 8;			// 上下の余白
constexpr float row = 28;			// 1行だけの文、入力欄、ボタンの高さ
constexpr float gap = 8;
constexpr float nameHeight = 20;
constexpr float namesGap = 6;		// ファイル名とボタンの間
constexpr float inputWidth = 96;
constexpr float inputPadding = 7;
constexpr size_t digits = 9;		// 入力できる桁数。これなら int に収まる

}

Sheet::Sheet(HWND parent, const Painter &source) : Part(parent, source), input(Window(), digits) {
	if (!input.Window()) {
		DestroyWindow(Window());
		return;
	}
	// 日本語入力がオンでも、数字、スペース、Enterがそのまま届くようにする
	ImmAssociateContext(input.Window(), nullptr);
	ImmAssociateContext(Window(), nullptr);
	input.onFocus = [this] {
		if (input.Focused()) {
			focused = content.buttons.size();
		}
		Redraw();
	};
	input.onKey = [this](WPARAM key, LPARAM lParam) { return Key(WM_KEYDOWN, key, lParam); };
}

bool Sheet::IsOpen() const {
	return open;
}

void Sheet::SetArea(const RECT &newArea) {
	area = newArea;
	Arrange();
}

void Sheet::Open(Content newContent, Done newDone) {
	Cancel();
	content = std::move(newContent);
	done = std::move(newDone);
	open = true;
	input.SetText({});
	Arrange();
	// Enterで決まるものがなければ、いちばん右の「やめる」から始める
	Focus(content.number ? content.buttons.size() : content.enter.value_or(std::max<size_t>(content.buttons.size(), 1) - 1));
}

void Sheet::Cancel() {
	if (open) {
		Finish(cancelled);
	}
}

void Sheet::Finish(int button) {
	const std::string typed = input.Text();
	const std::wstring number(typed.begin(), typed.end());
	const Done finished = std::exchange(done, {});
	open = false;
	// 隠す前に、キー入力を本体へ返す
	if (Window() && (GetFocus() == Window() || input.Focused())) {
		SetFocus(GetParent(Window()));
	}
	Place({});
	if (finished) {
		finished(button, number);
	}
}

void Sheet::Arrange() {
	if (!open || !Window()) {
		return;
	}
	const float width = Unscale(Window(), area.right - area.left);
	const float room = Unscale(Window(), area.bottom - area.top);
	const float right = width - side;

	const float textWidth = std::min(painter.Width(content.text), right - side - (content.number ? gap + inputWidth : 0));
	const float textHeight = painter.Height(content.text, textWidth);
	const float textRow = std::max(row, textHeight + 8);
	const float textTop = edge + (textRow - textHeight) / 2;
	const float textBottom = edge + textRow + (content.number ? gap : 0);	// 入力欄とボタンの枠を付けない

	buttonAreas = painter.Buttons(content.buttons, { side, 0, right, 0 }, row, gap);
	const float buttonsHeight = buttonAreas.empty() ? 0 : buttonAreas.back().bottom;

	// 高さが足りなければ、ファイル名を下から省く。ボタンは必ず下端に出す
	const auto needed = [&](size_t names) {
		return textBottom + (names ? static_cast<float>(names) * nameHeight + namesGap : 0) + buttonsHeight + edge + 1;
	};
	size_t names = content.names.size();
	while (names > 0 && needed(names) > room) {
		names--;
	}
	const float height = std::min(needed(names), Unscale(Window(), area.bottom));	// それでも入りきらなければ、上のパネルにも重ねる
	const float buttonsTop = height - 1 - edge - buttonsHeight;

	textArea = { side, textTop, side + textWidth, std::min(textTop + textHeight, buttonsTop) };
	inputArea = { textArea.right + gap, edge, textArea.right + gap + inputWidth, edge + row };
	nameAreas.clear();
	for (size_t i = 0; i < names; i++) {
		const float top = textBottom + static_cast<float>(i) * nameHeight;
		nameAreas.push_back({ side, top, right, top + nameHeight });
	}
	for (D2D1_RECT_F &each : buttonAreas) {
		each.top += buttonsTop;
		each.bottom += buttonsTop;
	}

	input.Place(content.number ? Pixels(Window(), { inputArea.left + inputPadding, inputArea.top + 1, inputArea.right - inputPadding, inputArea.bottom - 1 }) : RECT{});
	const int pixels = Scale(Window(), static_cast<int>(std::ceil(height)));
	const LONG top = std::clamp<LONG>(area.bottom - pixels, 0, area.top);
	Place({ area.left, top, area.right, std::min<LONG>(top + pixels, area.bottom) });
	Redraw();
}

void Sheet::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.panel);
	canvas.BottomLine(colors.track);
	canvas.Paragraph(content.text, textArea, colors.text);
	for (size_t i = 0; i < nameAreas.size(); i++) {
		const D2D1_RECT_F &each = nameAreas[i];
		canvas.Text(painter.Shorten(content.names[i], each.right - each.left), each, colors.text);
	}
	if (content.number) {
		canvas.Fill(inputArea, colors.body, 4);
		canvas.Frame(inputArea, input.Focused() ? colors.text : colors.track, 4);
	}
	for (size_t i = 0; i < buttonAreas.size(); i++) {
		canvas.Button(content.buttons[i], buttonAreas[i], GetFocus() == Window() && focused == i);
	}
}

void Sheet::Focus(size_t index) {
	focused = index;
	held = 0;
	SetFocus(content.number && focused == content.buttons.size() ? input.Window() : Window());
	Redraw();
}

bool Sheet::Key(UINT message, WPARAM key, LPARAM lParam) {
	const size_t count = content.buttons.size();
	// 離したときに決める。押したときだと、続きの改行や空白が本文に入る
	if (message == WM_KEYUP) {
		if (key != held || held == 0) {
			return false;
		}
		held = 0;
		Finish(static_cast<int>(key == VK_RETURN ? *content.enter : focused));
		return true;
	}
	switch (key) {
	case VK_TAB: {
		// 入力欄、ボタンの順に回る
		const size_t stops = count + (content.number ? 1 : 0);
		if (stops > 0) {
			Focus((focused + (GetKeyState(VK_SHIFT) < 0 ? stops - 1 : 1)) % stops);
		}
		return true;
	}
	case VK_RETURN:
		// 押し続けたままのものでは決めない
		if (content.enter && (focused == *content.enter || focused == count) && !(lParam & (1 << 30))) {
			Focus(*content.enter);		// 離したことは、入力欄ではなく、面で受け取る
			held = key;
		}
		return true;
	case VK_SPACE:
		if (focused < count) {
			held = key;
		}
		return focused < count;
	case VK_ESCAPE:
		Cancel();
		return true;
	}
	return false;
}

LRESULT Sheet::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_DPICHANGED_AFTERPARENT:
		Arrange();
		return 0;
	case WM_SETFOCUS:
		Focus(focused);
		return 0;
	case WM_KILLFOCUS:
		held = 0;
		Redraw();
		return 0;
	case WM_KEYDOWN:
	case WM_KEYUP:
		if (Key(message, wParam, lParam)) {
			return 0;
		}
		break;
	case WM_LBUTTONDOWN:
		Click(message, lParam, buttonAreas);
		Focus(focused);
		return 0;
	case WM_LBUTTONUP:
		if (const auto button = Click(message, lParam, buttonAreas)) {
			Finish(static_cast<int>(*button));
		}
		return 0;
	case WM_NOTIFY:
		input.Notify(*reinterpret_cast<const SCNotification *>(lParam));
		return 0;
	}
	return Part::Handle(message, wParam, lParam);
}
