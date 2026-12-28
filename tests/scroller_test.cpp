// 本物の本文を時間どおりに流し、止まり方と続き方を確かめる。
// 環境変数 SCROLL_MINUTES に分数を入れると、戻りと飛びを、その長さで調べる
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "app/Scroller.hpp"

#include <Scintilla.h>
#include <ole2.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <string>

namespace {

struct Stage {
	HWND parent = nullptr;
	const Painter painter;
	std::unique_ptr<Scroller> scroller;
	std::unique_ptr<Document> document;
	int stopped = 0;
	WNDPROC original = nullptr;
	int shift = 0;		// 本文を、1行に満たない画素だけずらした量

	// 1行10文字の本文を、だいたい rows 行だけ見える高さで出す
	Stage(int lines, double rows) {
		parent = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 400, 300, nullptr, nullptr, nullptr, nullptr);
		scroller = std::make_unique<Scroller>(parent, painter);
		document = std::make_unique<Document>(parent);
		scroller->onStop = [this] { stopped++; };
		SetPropW(document->Window(), L"stage", this);
		original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(document->Window(), GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Procedure)));
		std::string text;
		for (int i = 0; i < lines; i++) {
			text += "あいうえお かきくけこ" + std::string(i + 1 < lines ? "\n" : "");
		}
		document->Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
		Resize(400, rows);
		scroller->SetSpeed(800);		// 1秒に1.33行
	}
	~Stage() {
		scroller->Stop();
		document.reset();
		scroller.reset();
		DestroyWindow(parent);
	}
	void Resize(int width, double rows) {
		const int height = static_cast<int>(std::lround(rows * static_cast<double>(document->Send(SCI_TEXTHEIGHT))));
		document->Place({ 0, 0, width, height });
		scroller->SetArea({ 0, 0, 12, height });
	}
	static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
		Stage &stage = *static_cast<Stage *>(GetPropW(window, L"stage"));
		if (message == WM_APP + 0x3C0) {
			stage.shift = static_cast<int>(wParam);
		}
		return CallWindowProcW(stage.original, window, message, wParam, lParam);
	}
	int Pixels() const { return Top() * static_cast<int>(document->Send(SCI_TEXTHEIGHT)) + shift; }		// 流した量
	int Top() const { return static_cast<int>(document->Send(SCI_GETFIRSTVISIBLELINE)); }
	// 流れるのを待つ。実際にかかった秒数を返す
	double Wait(double seconds) {
		const ULONGLONG begun = GetTickCount64();
		while (static_cast<double>(GetTickCount64() - begun) < seconds * 1000) {
			MSG message;
			if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
				DispatchMessageW(&message);
			} else {
				Sleep(1);
			}
		}
		return static_cast<double>(GetTickCount64() - begun) / 1000;
	}
};

}

TEST_CASE("決めた速さで流れ、窓の3分の1から先は、本文が動く") {
	Stage stage(100, 6);
	CHECK_FALSE(IsWindowVisible(stage.scroller->Window()));
	stage.scroller->Start(*stage.document);
	CHECK(stage.scroller->Running());
	CHECK(IsWindowVisible(stage.scroller->Window()));
	const double begun = stage.Wait(1.1);
	CHECK(stage.Top() == 0);				// 印だけが下りる
	CHECK(stage.scroller->Line() == 1);
	const double spent = begun + stage.Wait(2.4);
	const double read = spent * 800 / 60 / 10;
	CHECK(std::abs(stage.scroller->Line() - read) <= 1.1);
	CHECK(std::abs(stage.Top() - (read - 2)) <= 1.1);

	// 利用者が動かしたら、そこから続ける
	stage.document->Send(SCI_SETFIRSTVISIBLELINE, 50);
	stage.Wait(0.3);
	CHECK(stage.Top() >= 50);
	CHECK(stage.scroller->Line() <= 53);
	stage.scroller->Jump(20);
	CHECK(stage.scroller->Line() == 20);
	CHECK(stage.Top() == 20);
	stage.scroller->Stop();
	CHECK(stage.stopped == 1);
	CHECK_FALSE(stage.scroller->Running());
	CHECK(stage.scroller->Line() == 20);		// 止めた行は、覚えておく
	CHECK_FALSE(IsWindowVisible(stage.scroller->Window()));
	const int top = stage.Top();
	stage.Wait(0.5);
	CHECK(stage.Top() == top);
}

TEST_CASE("流している間に、幅や文字サイズを変えても、読んでいた所を見失わない") {
	Stage stage(200, 6);
	stage.document->Send(SCI_SETFIRSTVISIBLELINE, 100);
	stage.scroller->Start(*stage.document);
	stage.Wait(0.2);
	for (const int width : { 120, 400, 90 }) {
		stage.Resize(width, 6);
		stage.Wait(0.1);
		CHECK(stage.scroller->Line() >= 100);
		CHECK(stage.scroller->Line() <= 101);
	}
	stage.document->SetView({ 200, true, true });
	stage.Wait(0.1);
	CHECK(stage.scroller->Line() >= 100);
	CHECK(stage.scroller->Line() <= 101);
	CHECK(stage.document->Send(SCI_DOCLINEFROMVISIBLE, static_cast<WPARAM>(stage.Top())) >= 98);
}

TEST_CASE("最後の行を読み終えたら止まる。もう一度始めたら、先頭から流す") {
	Stage stage(8, 6);
	stage.document->Send(SCI_SETENDATLASTLINE, FALSE);
	stage.document->Send(SCI_SETFIRSTVISIBLELINE, 5);
	stage.scroller->Start(*stage.document);
	for (int i = 0; i < 40 && stage.scroller->Running(); i++) {
		stage.Wait(0.1);
	}
	CHECK(stage.stopped == 1);
	CHECK(stage.Top() == 6);			// 最後の行が、上から3分の1まで上がっている
	stage.scroller->Start(*stage.document);
	stage.Wait(0.1);
	CHECK(stage.scroller->Running());
	CHECK(stage.Top() == 0);
	CHECK(stage.scroller->Line() == 0);
	stage.Wait(1.1);
	stage.scroller->Stop();
	CHECK(stage.stopped == 2);

	// 手で止めたら、印の所から続ける。大きく動かした後なら、窓のいちばん上の行から
	CHECK(stage.scroller->Line() == 1);
	stage.scroller->Start(*stage.document);
	CHECK(stage.scroller->Line() == 1);
	stage.scroller->Stop();
	stage.document->Send(SCI_SETFIRSTVISIBLELINE, 2);
	CHECK(stage.scroller->Line() == -1);
	stage.scroller->Start(*stage.document);
	CHECK(stage.scroller->Line() == 2);
	stage.scroller->Stop();

	// 残りが少なくても、短い本文でも、止めただけなら、先頭へは戻らない
	stage.document->Send(SCI_SETFIRSTVISIBLELINE, 7);
	stage.scroller->Start(*stage.document);
	stage.scroller->Stop();
	stage.scroller->Start(*stage.document);
	CHECK(stage.scroller->Line() == 7);
	stage.scroller->Forget();
	CHECK(stage.scroller->Line() == -1);
	stage.document->Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("あいうえお かきくけこ\nさしすせそ たちつてと"));
	stage.scroller->Start(*stage.document);
	stage.Wait(1.1);
	stage.scroller->Stop();
	stage.scroller->Start(*stage.document);
	CHECK(stage.scroller->Line() == 1);
	stage.scroller->Stop();
}

TEST_CASE("流している間、戻らず、飛ばない") {
	wchar_t minutes[16] = {};
	const bool asked = GetEnvironmentVariableW(L"SCROLL_MINUTES", minutes, static_cast<DWORD>(std::size(minutes))) > 0;
	const double seconds = asked ? std::stod(minutes) * 60 : 4;
	Stage stage(static_cast<int>(seconds * 2) + 20, 9);
	stage.document->SetView({ asked ? 100 : 400, true, true });
	stage.Resize(1200, 6);
	const double rows = 800 / 60. / 10;		// 1秒に進む行
	const double height = static_cast<double>(stage.document->Send(SCI_TEXTHEIGHT));
	stage.document->Send(SCI_SETFIRSTVISIBLELINE, 4);
	stage.scroller->Start(*stage.document);
	stage.scroller->Jump(4);
	stage.Wait(2);			// 印が3分の1まで下りるのを待つ
	const int begun = stage.Pixels();
	int before = begun;
	int back = 0;
	double usual = -height * rows * seconds;		// 時計どおりの所から、どれだけ先にいるか。始めの0.5秒と、その後で、いちばん大きいもの
	double most = usual;
	double spent = 0;
	const ULONGLONG start = GetTickCount64();
	while (spent < seconds) {
		stage.Wait(0.001);
		spent = static_cast<double>(GetTickCount64() - start) / 1000;
		const int now = stage.Pixels();
		back = std::max(back, before - now);
		double &ahead = spent < 0.5 ? usual : most;
		ahead = std::max(ahead, now - begun - spent * rows * height);		// 測るのが遅れると、小さく出るだけ
		before = now;
	}
	CHECK(stage.scroller->Running());
	CHECK(back == 0);
	CHECK(most - usual <= 0.05 * rows * height + 1);		// 時計とタイマーの刻みの分は許す
	CHECK(std::abs((before - begun) / height - spent * rows) < 0.3);
}

TEST_CASE("空の本文でも、止まる") {
	Stage stage(1, 6);
	stage.document->Send(SCI_CLEARALL);
	stage.scroller->Start(*stage.document);
	stage.Wait(1);
	CHECK(stage.stopped == 1);
	CHECK(stage.Top() == 0);
}

int main(int count, char **arguments) {
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(GetModuleHandleW(nullptr))) {
		return 1;
	}
	doctest::Context context(count, arguments);
	const int result = context.run();
	Scintilla_ReleaseResources();
	OleUninitialize();
	return result;
}
