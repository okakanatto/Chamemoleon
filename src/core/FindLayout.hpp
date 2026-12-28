#pragma once
#include <algorithm>
#include <cstddef>
#include <vector>

// 検索と置換の帯の配置。画面には触らない。長さはすべて96dpiでの値。
// 幅が足りなければ、4つの条件を、ボタン1つにまとめる
struct FindLayout {
	static constexpr float row = 28;		// 1段の高さ
	static constexpr float edge = 4;		// 段の上下と、段の間
	static constexpr float side = 6;		// 左右の余白
	static constexpr float icon = 28;
	static constexpr float all = 36;		// 「すべて置換」
	static constexpr float inside = 4;		// ひとまとまりの部品の間
	static constexpr float gap = 8;
	static constexpr float padding = 8;		// 入力欄の枠と文字の間
	static constexpr float inputMinimum = 160;	// 条件を並べて出すときの、入力欄の最小の幅
	static constexpr float inputMaximum = 360;
	static constexpr size_t choices = 4;	// 条件の数

	struct Area {
		float left = 0, top = 0, right = 0, bottom = 0;
	};

	bool wide = false;				// 条件を並べて出す
	Area search, previous, next, close;
	std::vector<Area> conditions;	// wide なら4つ。でなければ、まとめたもの1つ
	Area replacement, replace, replaceAll;	// 1段のときも求める

	void Arrange(float width) {
		// 入力欄を除いた、1段目の幅
		constexpr float narrow = side + (inside + icon) * 4 + side;
		constexpr float spread = narrow + (inside + icon) * static_cast<float>(choices - 1) + (gap - inside) * 2;
		wide = width >= spread + inputMinimum;
		const float room = std::max(width - (wide ? spread : narrow), 0.f);
		search = { side, edge, side + (wide ? std::min(room, inputMaximum) : room), edge + row };
		previous = After(search, inside, icon);
		next = After(previous, inside, icon);
		conditions = { After(next, wide ? gap : inside, icon) };
		while (wide && conditions.size() < choices) {
			conditions.push_back(After(conditions.back(), inside, icon));
		}
		close = { width - side - icon, edge, width - side, edge + row };

		// 2段目は、広ければ検索の欄と幅をそろえ、狭ければ幅を使い切る
		constexpr float second = side + inside + icon + inside + all + side;
		replacement = { side, search.bottom + edge, wide ? search.right : side + std::max(width - second, 0.f), search.bottom + edge + row };
		replace = After(replacement, inside, icon);
		replaceAll = After(replace, inside, all);
	}

private:
	static Area After(const Area &before, float space, float width) {
		const float left = before.right + space;
		return { left, before.top, left + width, before.bottom };
	}
};
