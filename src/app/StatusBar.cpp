#include "StatusBar.hpp"

#include <utility>

namespace {

constexpr float side = 10;
constexpr float gap = 16;

}

StatusBar::StatusBar(HWND parent, const Painter &source) : Part(parent, source) {
}

void StatusBar::Set(std::wstring newName, std::vector<std::wstring> newItems) {
	if (newName == name && newItems == items) {
		return;
	}
	name = std::move(newName);
	items = std::move(newItems);
	Redraw();
}

void StatusBar::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.bar);
	canvas.TopLine(colors.line);

	const float right = size.width - side;
	float left = side;
	if (!name.empty()) {
		const std::wstring shown = painter.Shorten(name, right - left);
		const float width = painter.Width(shown);
		canvas.Text(shown, { left, 1, left + width, size.height }, colors.text);
		left += width + gap;
	}
	for (const std::wstring &item : items) {
		const float width = painter.Width(item);
		if (left + width > right) {
			break;
		}
		canvas.Text(item, { left, 1, left + width, size.height }, colors.subText);
		left += width + gap;
	}
}
