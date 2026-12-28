// ビルド例（Linux）：g++ -std=c++20 -O2 -Isrc tests/auto_scroll_test.cpp -o t && ./t
#include "core/AutoScroll.hpp"
#include <cstdio>

static int failed = 0;

static void Expect(bool ok, const char *name) {
	if (!ok) {
		failed++;
	}
	std::printf("%s %s\n", ok ? "OK" : "NG", name);
}

static bool Near(double a, double b, double tolerance = 1e-6) {
	return std::abs(a - b) < tolerance;
}

int main() {
	// 3000字、200行、見えているのは15行。300字/分なら10分で読み終わる
	const double lpm = AutoScroll::LinesPerMinute(300, 3000, 200);
	for (const double frame : { 0.007, 0.016, 0.033, 0.1 }) {
		AutoScroll scroll;
		double seconds = 0;
		while (scroll.Step(frame, lpm, 15, 200)) {
			seconds += frame;
		}
		Expect(Near(seconds, 600, 0.2), "コマの間隔によらず、10分で読み終わる");
		Expect(Near(scroll.top, 195), "最後の行が、上から3分の1で止まる");
	}
	{
		AutoScroll scroll;
		scroll.Step(0.1, 60, 15, 200);
		Expect(scroll.top == 0 && Near(scroll.read, 0.1), "先頭では、印だけが先に下りる");
		bool forward = true;
		for (int i = 0; i < 5000; i++) {
			const double before = scroll.top;
			scroll.Step(0.016, 60, 15, 200);
			forward = forward && scroll.top >= before;
		}
		Expect(forward, "途中で戻らない");
		Expect(Near(scroll.read - scroll.top, 5), "印が3分の1に着いたら、本文が流れる");
	}
	{
		AutoScroll scroll;
		scroll.Step(30, 60, 15, 200);
		Expect(Near(scroll.read, 0.25), "長く止まった後も、一気に飛ばない");
	}
	{
		AutoScroll scroll;
		scroll.Jump(50);
		for (int i = 0; i < 1000; i++) {
			scroll.Step(0.016, 60, 15, 200);
		}
		scroll.Scrolled(20, 15);
		Expect(Near(scroll.read, 25), "上へ戻したら、そこから続く");
		scroll.Scrolled(100, 15);
		Expect(Near(scroll.read, 100), "下へ送ったら、一番上の行から続く");
		scroll.Jump(80);
		Expect(scroll.top == 80 && scroll.read == 80, "見出しへ飛ぶ");
	}
	{
		AutoScroll scroll;
		scroll.Scrolled(7.4, 15);
		scroll.Settle(15);
		Expect(scroll.top == 7 && scroll.Offset(24) == 0, "手で止めたら、行にそろう");
	}
	{
		AutoScroll scroll;
		bool running = true;
		for (int i = 0; i < 100 && running; i++) {
			running = scroll.Step(0.1, 60, 15, 0);
		}
		Expect(!running, "空の原稿では、すぐ止まる");
		Expect(Near(AutoScroll::LinesPerMinute(300, 10, 100), 37.5), "空行ばかりでも、速くなりすぎない");
	}
	Expect(Near(200 / AutoScroll::LinesPerMinute(300, 3000, 200), 320 / AutoScroll::LinesPerMinute(300, 3000, 320)), "幅を変えて行数が増えても、読み終わる時間は同じ");
	std::printf("失敗 %d件\n", failed);
	return failed != 0;
}
