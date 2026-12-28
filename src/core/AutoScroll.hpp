#pragma once
#include <algorithm>
#include <cmath>

// 文字送りの計算。動作は auto_scroll_test.cpp で確認済み。
// 画面には触らない。位置の単位は「見た目の行」（折り返し後の行）で、小数を持つ。
struct AutoScroll {
	double top = 0;		// 窓の一番上に来ている行
	double read = 0;	// いま読む行。必ず top 以上、top + visible/3 以下

	// 字/分 を 行/分 に直す。空行の多い原稿で速くなりすぎないよう、1行の平均を8字以上とみなす
	static double LinesPerMinute(double charsPerMinute, double chars, double lines) {
		return charsPerMinute / std::max(8.0, chars / std::max(1.0, lines));
	}
	// 1コマ進める。末尾まで読み終えたら false
	bool Step(double seconds, double linesPerMinute, double visible, double total) {
		read += linesPerMinute / 60 * std::min(seconds, 0.25);
		read = std::min(read, total);
		top = std::max(top, read - visible / 3);
		return read < total;
	}
	// 利用者がホイールやキーで動かした
	void Scrolled(double newTop, double visible) {
		top = newTop;
		read = std::clamp(read, top, top + visible / 3);
	}
	// 先頭、見出しなどへ飛ぶ
	void Jump(double line) { top = read = line; }
	// 手で止めたとき、近い方の行にそろえる
	void Settle(double visible) { Scrolled(std::round(top), visible); }

	int FirstLine() const { return static_cast<int>(std::floor(top)); }
	int Offset(int lineHeight) const { return static_cast<int>((top - std::floor(top)) * lineHeight); }
};
