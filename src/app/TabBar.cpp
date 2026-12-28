#include "TabBar.hpp"

#include <windowsx.h>

#include <optional>
#include <utility>

namespace {

constexpr float padding = 12;			// タブの左右の余白
constexpr float radius = 4;
constexpr wchar_t mark[] = L" *";		// 未保存

}

TabBar::TabBar(HWND parent, const Painter &source) : Part(parent, source) {
}

void TabBar::Set(std::vector<Tab> newTabs, size_t newCurrent) {
	if (newTabs == tabs && newCurrent == current) {
		return;
	}
	tabs = std::move(newTabs);
	current = newCurrent;
	widths.clear();
	for (const Tab &tab : tabs) {
		widths.push_back(painter.Width(tab.name) + (tab.modified ? painter.Width(mark) : 0) + padding * 2);
	}
	pressed.reset();
	Arrange();
	HideTip();
}

void TabBar::Arrange() {
	RECT client = {};
	if (GetClientRect(Window(), &client)) {
		layout.Arrange(widths, current, Unscale(Window(), client.right));
		Redraw();
	}
}

void TabBar::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.bar);
	for (size_t i = 0; i < layout.spans.size(); i++) {
		const Tab &tab = tabs[layout.first + i];
		const bool active = layout.first + i == current;
		const auto [left, right] = layout.spans[i];
		if (active) {
			// 下の角も丸くなるので、段の外まで描いて切る
			const D2D1_RECT_F shape = { left - 1, 0, right + 1, size.height + radius * 2 };
			canvas.Fill(shape, colors.body, radius + 1);
			canvas.Frame(shape, colors.line, radius + 1);
		}
		const float room = right - left - padding * 2 + 0.5f;		// 計算の誤差で、収まる名前を省かない
		const std::wstring name = tab.modified
			? painter.Shorten(tab.name, room - painter.Width(mark)) + mark : painter.Shorten(tab.name, room);
		canvas.Text(name, { left + padding, 1, right - padding, size.height - 1 }, active ? colors.text : colors.subText);
	}
	if (layout.more) {
		const float left = size.width - TabLayout::side - TabLayout::button;
		canvas.Draw(Icon::Down, { left + (TabLayout::button - 16) / 2, 6 }, colors.text);
	}
	canvas.BottomLine(colors.line);
}

std::optional<size_t> TabBar::Hit(LPARAM lParam) const {
	const float x = Unscale(Window(), GET_X_LPARAM(lParam));
	for (size_t i = 0; i < layout.spans.size(); i++) {
		if (x >= layout.spans[i].left && x < layout.spans[i].right) {
			return layout.first + i;
		}
	}
	RECT client = {};
	GetClientRect(Window(), &client);
	if (layout.more && x >= Unscale(Window(), client.right) - TabLayout::side - TabLayout::button) {
		return tabs.size();
	}
	return std::nullopt;
}

std::wstring TabBar::TipAt(LPARAM lParam) const {
	const auto hit = Hit(lParam);
	return !hit ? std::wstring() : *hit < tabs.size() ? tabs[*hit].tip : L"ほかのタブ";
}

LRESULT TabBar::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_SIZE:
	case WM_DPICHANGED_AFTERPARENT:
		Arrange();
		return 0;
	case WM_LBUTTONDOWN:
		if (const auto hit = Hit(lParam)) {
			if (*hit == tabs.size()) {
				ShowList();
			} else if (*hit != current && onSelect) {
				onSelect(*hit);
			}
		}
		return 0;
	case WM_MBUTTONDOWN:
		pressed = Hit(lParam);
		return 0;
	case WM_MBUTTONUP: {
		const auto hit = Hit(lParam);
		if (hit && hit == std::exchange(pressed, std::nullopt) && *hit < tabs.size() && onClose) {
			onClose(*hit);
		}
		return 0;
	}
	case WM_MOUSELEAVE:
		pressed.reset();
		break;
	}
	return Part::Handle(message, wParam, lParam);
}

void TabBar::ShowList() {
	HideTip();
	const HMENU menu = CreatePopupMenu();
	if (!menu) {
		return;
	}
	for (size_t i = 0; i < tabs.size(); i++) {
		if (i >= layout.first && i < layout.first + layout.spans.size()) {
			continue;
		}
		const std::wstring name = painter.MenuName(tabs[i].name) + (tabs[i].modified ? mark : L"");
		AppendMenuW(menu, MF_STRING, i + 1, name.c_str());
	}
	// ▾ のすぐ下に、右をそろえて出す。下に入らなければ、▾ を避けて上に出す
	TPMPARAMS avoid = {};
	avoid.cbSize = sizeof avoid;
	GetClientRect(Window(), &avoid.rcExclude);
	avoid.rcExclude.right -= Scale(Window(), static_cast<int>(TabLayout::side));
	avoid.rcExclude.left = avoid.rcExclude.right - Scale(Window(), static_cast<int>(TabLayout::button));
	MapWindowPoints(Window(), nullptr, reinterpret_cast<POINT *>(&avoid.rcExclude), 2);
	// 持ち主は本体。メニューを隠す処理が、本体へのメッセージに頼っている
	const HWND owner = GetAncestor(Window(), GA_ROOT);
	std::optional<Front> front(std::in_place, owner);
	const BOOL chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_VERTICAL,
		avoid.rcExclude.right, avoid.rcExclude.bottom, owner, &avoid);
	DestroyMenu(menu);
	front.reset();		// 移る前に返す。移ると、キー入力の相手が変わる
	// 出している間に、タブが減ったり、窓が消えたりしていることがある
	const size_t index = static_cast<size_t>(chosen) - 1;
	if (Window() && chosen > 0 && index < tabs.size() && onSelect) {
		onSelect(index);
	}
}
