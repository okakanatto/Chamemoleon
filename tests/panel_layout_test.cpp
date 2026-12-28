#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "core/PanelLayout.hpp"
#include "core/Slider.hpp"

#include <vector>

namespace {

using Layout = PanelLayout;

constexpr float error = 0.01f;	// 小数の計算の誤差

// 12pxの文字での例。1文字が12で、端数を切り上げてある
const Layout::Widths usual = { { 25, 25, 37 }, { 49, 31, 26 } };
// 字の幅が違うフォント
const Layout::Widths fonts[] = {
	usual,
	{ { 24, 24, 36 }, { 48, 31, 25 } },
	{ { 22, 23, 32 }, { 44, 28, 22 } },
	{ { 27, 27, 40 }, { 55, 36, 29 } },
};

Layout Arranged(const Layout::Widths &widths, float width) {
	Layout layout;
	layout.Arrange(widths, width);
	return layout;
}

// その段階に要る幅。収まる幅を狭めていき、段階が変わる手前を探す
float Needed(Layout::Stage stage) {
	float width = 2000;
	while (Arranged(usual, width - 1).stage <= stage && width > 240) {
		width--;
	}
	return width;
}

// 守られるはずのことを調べ、破られた最初の1つを返す。なければ空
const char *Broken(const Layout &layout, float width) {
	float end = Layout::side;
	for (const Layout::Area &each : layout.items) {
		if (!each.Shown()) {
			continue;
		}
		if (end > Layout::side && each.left < end + Layout::inside - error) {
			return "重なる";
		}
		if (each.trackRight > 0 && (each.trackLeft <= each.left || each.trackRight >= each.right)) {
			return "溝が、名前か値に重なる";
		}
		end = each.right;
	}
	if (end > width - Layout::side + error) {
		return "見切れる";
	}
	for (const Layout::Item item : { Layout::Menu, Layout::Eyes, Layout::Pin, Layout::Play, Layout::Top }) {
		if (!layout.items[item].Shown()) {
			return "いつも出すはずのものがない";
		}
	}
	const bool everySlider = layout.items[Layout::Speed].Shown() && layout.items[Layout::Size].Shown() && layout.items[Layout::Transparency].Shown();
	return everySlider == layout.items[Layout::Adjust].Shown() ? "スライダーが足りないのに「調整」がないか、その逆" : nullptr;
}

}

TEST_CASE("幅240〜2000のどこでも、1段に収まり、見切れない") {
	for (const Layout::Widths &widths : fonts) {
		for (const float scale : { 1.f, 1.25f, 1.5f, 1.75f, 2.f }) {
			Layout::Stage before = Layout::D;
			for (int pixels = static_cast<int>(240 * scale); pixels <= 2000 * scale; pixels++) {
				const float width = static_cast<float>(pixels) / scale;
				const Layout layout = Arranged(widths, width);
				const char *broken = Broken(layout, width);
				if (layout.stage > before) {
					broken = "広げたのに、狭い段階になる";
				}
				before = layout.stage;
				if (broken) {
					INFO("幅", pixels, "画素、", scale, "倍");
					FAIL_CHECK(broken);
				}
			}
			CHECK(before == Layout::A);
		}
	}
}

TEST_CASE("段階が変わる幅") {
	CHECK(Needed(Layout::A) == 767);
	CHECK(Needed(Layout::B) == 647);
	CHECK(Needed(Layout::C) == 406);
	CHECK(Needed(Layout::D) == 240);
	CHECK(Arranged(usual, 240).items[Layout::Adjust].right == 234);
	CHECK(Arranged(usual, 100).stage == Layout::D);
}

TEST_CASE("ボタンは、どの段階でも同じ所に出す") {
	for (const float width : { 240.f, 420.f, 720.f, 960.f }) {
		const Layout layout = Arranged(usual, width);
		CHECK(layout.items[Layout::Eyes].left == 42);
		CHECK(layout.items[Layout::Eyes].right == 102);
		CHECK(layout.items[Layout::Pin].left == 110);
		CHECK(layout.items[Layout::Play].left == 142);
		CHECK(layout.items[Layout::Top].left == 174);
	}
}

TEST_CASE("「調整」の面は、最小の幅でもスライダーを動かせる") {
	for (const Layout::Widths &widths : fonts) {
		const Layout::Area row = Layout::SheetRow(widths, 240);
		CHECK(row.trackLeft - row.left >= widths.names[2] + Layout::beside);
		CHECK(row.right - row.trackRight >= widths.values[0] + Layout::beside);
		CHECK(row.trackRight - row.trackLeft > 100);
	}
	CHECK(Layout::sheetHeight == 100);
}

TEST_CASE("スライダーの、値と場所") {
	for (const Slider &slider : { speedSlider, sizeSlider, transparencySlider }) {
		CHECK(slider.Place(slider.minimum) == 0);
		CHECK(slider.Place(slider.maximum) == 1);
		for (int value = slider.minimum; value <= slider.maximum; value += slider.step) {
			CHECK(slider.Value(slider.Place(value)) == value);
		}
		CHECK(slider.Value(-1) == slider.minimum);
		CHECK(slider.Value(2) == slider.maximum);
		CHECK(slider.Fit(100000) == slider.maximum);
		CHECK(slider.Fit(-100000) == slider.minimum);
	}
	CHECK(speedSlider.Place(300) == doctest::Approx(0.528).epsilon(0.001));
	CHECK(sizeSlider.Place(100) == doctest::Approx(1 / 3.0));		// 50→100と、200→400が、同じ長さ
	CHECK(sizeSlider.Place(400) - sizeSlider.Place(200) == doctest::Approx(sizeSlider.Place(100)));
	CHECK(transparencySlider.Place(25) == doctest::Approx(0.3125));
	CHECK(sizeSlider.Fit(104) == 100);
	CHECK(transparencySlider.Fit(23) == 25);
}
