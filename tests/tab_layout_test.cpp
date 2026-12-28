#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "core/TabLayout.hpp"

#include <vector>

namespace {

constexpr float error = 0.01f;	// 小数の計算の誤差

struct Names {
	const char *title;
	float (*width)(size_t index);
};
const Names names[] = {
	{ "短い名前", [](size_t) { return 30.f; } },
	{ "ふつうの名前", [](size_t i) { return 90.f + static_cast<float>(i * 37 % 60); } },
	{ "長い名前", [](size_t) { return 900.f; } },
	{ "長さがまちまち", [](size_t i) { return static_cast<float>(i * 97 % 400); } },
};

std::vector<float> Widths(const Names &kind, size_t count) {
	std::vector<float> widths;
	for (size_t i = 0; i < count; i++) {
		widths.push_back(kind.width(i));
	}
	return widths;
}

// 守られるはずのことを調べ、破られた最初の1つを返す。なければ空
const char *Broken(const TabLayout &layout, const std::vector<float> &widths, size_t current, float width) {
	const size_t count = layout.spans.size();
	if (count == 0 || layout.first + count > widths.size()) {
		return "ないタブを見せている";
	}
	if (current < layout.first || current >= layout.first + count) {
		return "今のタブが見えない";
	}
	if (layout.more != (count < widths.size())) {
		return "一覧の要る、要らないが違う";
	}
	const float end = width - TabLayout::side - (layout.more ? TabLayout::button : 0);
	if (layout.spans.back().right > end + error) {
		return "段からはみ出す";
	}
	if (layout.more && static_cast<float>(widths.size()) * TabLayout::minimum <= width - TabLayout::side * 2) {
		return "縮めれば全部入るのに、一覧に回している";
	}
	if (layout.more && static_cast<float>(count + 1) * TabLayout::minimum <= end - TabLayout::side) {
		return "もう1つ入るのに、一覧に回している";
	}
	float left = TabLayout::side;
	float largest = 0;
	for (const auto &span : layout.spans) {
		if (span.left != left) {
			return "すき間か重なりがある";
		}
		left = span.right;
		largest = std::max(largest, span.right - span.left);
	}
	bool shrunk = false;
	for (size_t i = 0; i < count; i++) {
		const float actual = layout.spans[i].right - layout.spans[i].left;
		const float wanted = std::clamp(widths[layout.first + i], TabLayout::minimum, TabLayout::maximum);
		if (actual < TabLayout::minimum - error || actual > wanted + error) {
			return "幅が範囲の外";
		}
		if (actual < wanted - error) {
			shrunk = true;
			if (actual < largest - error) {
				return "縮めたタブの幅が、そろっていない";
			}
		}
	}
	if (shrunk && layout.spans.back().right < end - error) {
		return "空きがあるのに縮めている";
	}
	return nullptr;
}

}

TEST_CASE("どの幅、どの個数でも、1段に収まり、今のタブが見える") {
	for (const Names &kind : names) {
		INFO(kind.title);
		for (size_t count = 1; count <= 60; count++) {
			const std::vector<float> widths = Widths(kind, count);
			for (int width = 240; width <= 2000; width++) {
				TabLayout layout;
				// 並びをずらしながら、左端、中ほど、右端を選ぶ
				for (const size_t current : { size_t(0), count / 2, count - 1, count / 3 }) {
					layout.Arrange(widths, current, static_cast<float>(width));
					if (const char *broken = Broken(layout, widths, current, static_cast<float>(width))) {
						INFO("幅", width, "、", count, "個の", current, "番");
						FAIL_CHECK(broken);
					}
				}
			}
		}
	}
}

TEST_CASE("拡大率で幅が小数になっても、同じことが成り立つ") {
	const std::vector<float> widths = Widths(names[3], 12);
	for (const float scale : { 1.25f, 1.5f, 1.75f, 2.f }) {
		for (int pixels = 480; pixels <= 3000; pixels++) {
			TabLayout layout;
			const float width = static_cast<float>(pixels) / scale;
			layout.Arrange(widths, 11, width);
			if (const char *broken = Broken(layout, widths, 11, width)) {
				INFO("幅", pixels, "画素、", scale, "倍");
				FAIL_CHECK(broken);
			}
		}
	}
}

TEST_CASE("入るうちは、名前に合わせた幅にする") {
	TabLayout layout;
	layout.Arrange({ 40, 100, 300 }, 0, 960);
	REQUIRE(layout.spans.size() == 3);
	CHECK(layout.spans[0].left == 6);
	CHECK(layout.spans[0].right == 86);
	CHECK(layout.spans[1].right == 186);
	CHECK(layout.spans[2].right == 386);
	CHECK_FALSE(layout.more);
}

TEST_CASE("入りきらなければ、長いものから縮める") {
	TabLayout layout;
	layout.Arrange({ 90, 200, 200 }, 0, 6 + 90 + 150 + 150 + 6);
	REQUIRE(layout.spans.size() == 3);
	CHECK(layout.spans[0].right == 96);
	CHECK(layout.spans[1].right == 246);
	CHECK(layout.spans[2].right == 396);
}

TEST_CASE("見えているタブへ移っても、並びはずれない") {
	const std::vector<float> widths(40, 100);
	TabLayout layout;
	layout.Arrange(widths, 20, 420);
	const size_t first = layout.first;
	const size_t count = layout.spans.size();
	REQUIRE(count == 4);
	for (size_t i = 0; i < count; i++) {
		layout.Arrange(widths, first + i, 420);
		CHECK(layout.first == first);
	}
	layout.Arrange(widths, first + count, 420);
	CHECK(layout.first == first + 1);
}

TEST_CASE("タブが減ったら、右に空きを残さない") {
	TabLayout layout;
	layout.Arrange(std::vector<float>(40, 100), 39, 420);
	layout.Arrange(std::vector<float>(5, 100), 4, 420);
	CHECK(layout.first == 0);
	CHECK(layout.spans.size() == 5);
	layout.Arrange({}, 0, 420);
	CHECK(layout.spans.empty());
}

TEST_CASE("幅が足りなくても、今のタブだけは出す") {
	TabLayout layout;
	layout.Arrange({ 100, 100, 100 }, 1, 0);
	CHECK(layout.first == 1);
	CHECK(layout.spans.size() == 1);
	CHECK(layout.more);
}
