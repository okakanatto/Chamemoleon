#pragma once
#include <algorithm>
#include <cstddef>
#include <vector>

// タブの段の配置。画面には触らない。長さはすべて96dpiでの値。
// 1段に入るだけ見せ、入りきらない分は、右端の一覧（▾）に回す
struct TabLayout {
	static constexpr float side = 6;		// 段の左右の余白
	static constexpr float minimum = 80;
	static constexpr float maximum = 200;
	static constexpr float button = 28;		// ▾ の幅

	struct Span {
		float left = 0;
		float right = 0;
	};

	size_t first = 0;			// 左端に見せるタブ
	std::vector<Span> spans;	// 見せるタブの位置。左から
	bool more = false;			// 見せていないタブがある。width の右端に ▾ を出す

	// widths は、名前に合わせた幅。width は段の幅。
	// 今のタブがもう見えていれば、並びをずらさない
	void Arrange(std::vector<float> widths, size_t current, float width) {
		spans.clear();
		more = false;
		if (widths.empty()) {
			first = 0;
			return;
		}
		for (float &each : widths) {
			each = std::clamp(each, minimum, maximum);
		}
		float room = width - side * 2;
		size_t count = widths.size();
		if (static_cast<float>(count) * minimum > room) {
			room = std::max(room - button, minimum);
			count = std::min(count, static_cast<size_t>(room / minimum));
			more = count < widths.size();
		}
		first = std::min({ first, widths.size() - count, current });
		if (current >= first + count) {
			first = current + 1 - count;
		}

		const auto begin = widths.begin() + static_cast<std::ptrdiff_t>(first);
		const std::vector<float> shown(begin, begin + static_cast<std::ptrdiff_t>(count));
		const float limit = Limit(shown, room);
		float left = side;
		for (const float each : shown) {
			spans.push_back({ left, left + std::min(each, limit) });
			left = spans.back().right;
		}
	}

private:
	// 合わせて room に収まる、1つの幅の上限。長いものから縮めて、幅をそろえる
	static float Limit(std::vector<float> widths, float room) {
		std::sort(widths.begin(), widths.end());
		size_t rest = widths.size();
		for (const float each : widths) {
			const float even = room / static_cast<float>(rest--);
			if (each >= even) {
				return even;
			}
			room -= each;
		}
		return maximum;
	}
};
