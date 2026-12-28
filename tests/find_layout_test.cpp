#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "core/FindLayout.hpp"

#include <cmath>
#include <vector>

namespace {

using Area = FindLayout::Area;

constexpr float error = 0.01f;	// 小数の計算の誤差

float Width(const Area &area) {
	return area.right - area.left;
}

FindLayout Arranged(float width) {
	FindLayout layout;
	layout.Arrange(width);
	return layout;
}

// 並びが左から右へ重ならず、段の中に収まっているか
bool Ordered(const std::vector<Area> &areas, float top, float width) {
	float left = FindLayout::side;
	for (const Area &each : areas) {
		if (each.left < left - error || each.right <= each.left || each.top != top || each.bottom != top + FindLayout::row) {
			return false;
		}
		left = each.right + FindLayout::inside;
	}
	return areas.back().right <= width - FindLayout::side + error;
}

// 守られるはずのことを調べ、破られた最初の1つを返す。なければ空
const char *Broken(const FindLayout &layout, float width) {
	std::vector<Area> first = { layout.search, layout.previous, layout.next };
	first.insert(first.end(), layout.conditions.begin(), layout.conditions.end());
	first.push_back(layout.close);
	if (!Ordered(first, FindLayout::edge, width)) {
		return "1段目がはみ出すか、重なる";
	}
	if (!Ordered({ layout.replacement, layout.replace, layout.replaceAll }, FindLayout::edge * 2 + FindLayout::row, width)) {
		return "2段目がはみ出すか、重なる";
	}
	if (layout.close.right != width - FindLayout::side) {
		return "× が右端にない";
	}
	if (layout.conditions.size() != (layout.wide ? FindLayout::choices : 1)) {
		return "条件の数が違う";
	}
	if (Width(layout.search) < (layout.wide ? FindLayout::inputMinimum : 100) - error || Width(layout.replacement) < 100) {
		return "入力欄が狭すぎる";
	}
	if (layout.wide && (Width(layout.search) > FindLayout::inputMaximum || layout.search.right != layout.replacement.right)) {
		return "広いときの、入力欄の幅が違う";
	}
	if (!layout.wide && std::abs(layout.close.left - FindLayout::inside - layout.conditions[0].right) > error) {
		return "狭いのに、幅を使い切っていない";
	}
	return nullptr;
}

}

TEST_CASE("幅240〜2000のどこでも、2段に収まり、見切れない") {
	for (const float scale : { 1.f, 1.25f, 1.5f, 1.75f, 2.f }) {
		for (int pixels = static_cast<int>(240 * scale); pixels <= 2000 * scale; pixels++) {
			const float width = static_cast<float>(pixels) / scale;
			if (const char *broken = Broken(Arranged(width), width)) {
				INFO("幅", pixels, "画素、", scale, "倍");
				FAIL_CHECK(broken);
			}
		}
	}
}

TEST_CASE("条件を並べて出すのは、入力欄が160とれる幅から") {
	CHECK_FALSE(Arranged(403).wide);
	CHECK(Width(Arranged(403).search) == 263);
	CHECK(Arranged(404).wide);
	CHECK(Width(Arranged(404).search) == 160);
	CHECK(Width(Arranged(604).search) == 360);
	CHECK(Width(Arranged(960).search) == 360);
	CHECK(Width(Arranged(240).search) == 100);
	CHECK(Width(Arranged(240).replacement) == 156);
	CHECK(Width(Arranged(0).search) == 0);
	CHECK(Width(Arranged(0).replacement) == 0);
}

TEST_CASE("狭い所で置き直しても、前の並びが残らない") {
	FindLayout layout;
	layout.Arrange(960);
	CHECK(layout.conditions.size() == 4);
	layout.Arrange(240);
	CHECK(layout.conditions.size() == 1);
}
