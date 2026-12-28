#pragma once
#include <algorithm>
#include <array>
#include <cstddef>

// 操作パネルの配置。画面には触らない。長さはすべて96dpiでの値。
// いつも1段。幅が足りなければ、スライダーを縮め、「調整」の面へ移す
struct PanelLayout {
	static constexpr float height = 40;
	static constexpr float row = 28;		// 部品の高さ
	static constexpr float side = 6;		// 左右の余白
	static constexpr float inside = 4;		// ひとまとまりのボタンの間
	static constexpr float gap = 8;
	static constexpr float around = 14;		// スライダーの前後
	static constexpr float eyes = 60;		// 2つの目を囲む枠
	static constexpr float beside = 6;		// 名前、溝、値の間
	// 「調整」の面
	static constexpr float sheetEdge = 8;	// 上下の余白
	static constexpr float sheetSide = 10;
	static constexpr float sheetHeight = sheetEdge * 2 + row * 3;

	enum Item : size_t { Menu, Eyes, Pin, Play, Top, Speed, Size, Transparency, Adjust, itemCount };
	enum Stage { A, B, C, D };		// 広い順

	// 文字の幅。余白は含まない。値は、取りうる最も長いもの
	struct Widths {
		std::array<float, 3> names = {};	// 速さ、文字、透明度
		std::array<float, 3> values = {};
	};
	struct Area {
		float left = 0;
		float right = 0;
		float trackLeft = 0;		// スライダーの溝
		float trackRight = 0;
		bool Shown() const { return right > left; }
	};

	Stage stage = A;
	std::array<Area, itemCount> items;		// 出していないものは、幅が0

	void Arrange(const Widths &widths, float width) {
		stage = A;
		while (Place(widths) > width && stage < D) {
			stage = static_cast<Stage>(stage + 1);
		}
	}

	// 「調整」の面の、スライダー1段。溝の長さを3段でそろえる
	static Area SheetRow(const Widths &widths, float width) {
		const float name = std::max(36.f, *std::max_element(widths.names.begin(), widths.names.end()));
		const float value = std::max(52.f, *std::max_element(widths.values.begin(), widths.values.end()));
		return { sheetSide, width - sheetSide, sheetSide + name + beside, width - sheetSide - value - beside };
	}

private:
	// 今の段階の並びで置き、要る幅を返す
	float Place(const Widths &widths) {
		items = {};
		float end = side;
		Item last = itemCount;
		const auto add = [&](Item item, float length) -> Area & {
			const float left = last == itemCount ? side : end + Space(last, item);
			end = left + length;
			last = item;
			return items[item] = { left, end };
		};
		add(Menu, row);
		add(Eyes, eyes);
		add(Pin, row);
		add(Play, row);
		add(Top, row);
		const size_t sliders = stage <= B ? 3 : stage == C ? 1 : 0;
		const float track = stage == A ? 96.f : 56.f;
		for (size_t i = 0; i < sliders; i++) {
			Area &area = add(static_cast<Item>(Speed + i), widths.names[i] + beside + track + beside + widths.values[i]);
			area.trackLeft = area.left + widths.names[i] + beside;
			area.trackRight = area.trackLeft + track;
		}
		if (stage >= C) {
			add(Adjust, row);
		}
		return end + side;
	}

	static float Space(Item before, Item item) {
		const auto slider = [](Item each) { return each >= Speed && each <= Transparency; };
		if (slider(before) || slider(item)) {
			return around;
		}
		return before >= Pin ? inside : gap;
	}
};
