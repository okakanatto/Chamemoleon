#pragma once
#include "Paint.hpp"
#include "core/TabLayout.hpp"

#include <functional>
#include <optional>
#include <vector>

// タブの段。段は増やさず、入りきらない分は右端の一覧から選ぶ
class TabBar : public Part {
public:
	static constexpr int height = 28;	// 96dpiでの値

	struct Tab {
		std::wstring name;
		std::wstring tip;		// 乗せたときに出す説明
		bool modified = false;
		bool operator==(const Tab &) const = default;
	};

	TabBar(HWND parent, const Painter &painter);
	using Part::Place;
	void Set(std::vector<Tab> tabs, size_t current);	// 今のタブは、必ず段の中に見せる。変わらなければ描き直さない

	std::function<void(size_t)> onSelect;				// 今のタブを押したときは呼ばない
	std::function<void(size_t)> onClose;				// 中クリック

private:
	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;
	std::wstring TipAt(LPARAM lParam) const override;
	void Arrange();
	std::optional<size_t> Hit(LPARAM lParam) const;		// マウスの下のタブ。▾ なら tabs.size()
	void ShowList();

	std::vector<Tab> tabs;
	size_t current = 0;
	std::vector<float> widths;		// 名前に合わせた幅
	TabLayout layout;
	std::optional<size_t> pressed;	// 中ボタンで押しているタブ
};
