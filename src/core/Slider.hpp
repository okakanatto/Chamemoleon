#pragma once
#include <algorithm>
#include <cmath>

// スライダーの目盛り。値と、溝の中の場所（左端が0、右端が1）を行き来する
struct Slider {
	int minimum;
	int maximum;
	int step;
	bool even;		// 値が等間隔。でなければ、倍率が等間隔

	// 刻みに合わせ、範囲に入れる
	int Fit(double value) const {
		return std::clamp(static_cast<int>(std::lround(value / step)) * step, minimum, maximum);
	}
	double Place(int value) const {
		return even ? static_cast<double>(value - minimum) / (maximum - minimum)
			: std::log(static_cast<double>(value) / minimum) / std::log(static_cast<double>(maximum) / minimum);
	}
	int Value(double place) const {
		const double inside = std::clamp(place, 0.0, 1.0);
		return Fit(even ? minimum + inside * (maximum - minimum) : minimum * std::pow(static_cast<double>(maximum) / minimum, inside));
	}
};

inline constexpr Slider speedSlider = { 100, 800, 10, false };		// 文字送りの速さ。1分あたりの文字数
inline constexpr Slider sizeSlider = { 50, 400, 10, false };		// 文字サイズ（%）
inline constexpr Slider transparencySlider = { 0, 80, 5, true };	// 透明度（%）
