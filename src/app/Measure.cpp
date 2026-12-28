#include "Measure.hpp"

#include "File.hpp"

#include <Scintilla.h>
#include <psapi.h>

#include <cstdio>
#include <vector>

namespace {

// 100ナノ秒の数
ULONGLONG Count(const FILETIME &time) {
	return static_cast<ULONGLONG>(time.dwHighDateTime) << 32 | time.dwLowDateTime;
}

// 起動してからの時間と、使ったCPUの時間。ミリ秒
struct Clock {
	double running = 0;
	double used = 0;
	Clock() {
		FILETIME created, exited, kernel, user, now;
		GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
		GetSystemTimePreciseAsFileTime(&now);
		running = static_cast<double>(Count(now) - Count(created)) / 10000;
		used = static_cast<double>(Count(kernel) + Count(user)) / 10000;
	}
};

void Drain(MainWindow &window) {
	MSG message;
	while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
		if (!window.Translate(message)) {
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
	}
}

// その間に使った、1コアに対するCPUの割合（%）
double Load(MainWindow &window, double milliseconds) {
	const Clock begun;
	double spent = 0;
	while (spent < milliseconds) {
		MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(milliseconds - spent) + 1, QS_ALLINPUT);
		Drain(window);
		spent = Clock().running - begun.running;
	}
	return (Clock().used - begun.used) / spent * 100;
}

// ほかのプロセスと分け合っていないメモリー。タスクマネージャーに出る量。MB
double Memory() {
	std::vector<ULONG_PTR> pages(1 << 16);
	while (!K32QueryWorkingSet(GetCurrentProcess(), pages.data(), static_cast<DWORD>(pages.size() * sizeof(ULONG_PTR)))) {
		if (GetLastError() != ERROR_BAD_LENGTH) {
			return 0;
		}
		pages.resize(pages.size() * 2);
	}
	size_t count = 0;
	for (size_t i = 1; i <= pages[0]; i++) {
		count += !reinterpret_cast<const PSAPI_WORKING_SET_BLOCK &>(pages[i]).Shared;
	}
	return static_cast<double>(count) * 4096 / (1024 * 1024);
}

}

void Measure(MainWindow &window, const std::wstring &output) {
	const HWND hwnd = window.Window();
	UpdateWindow(window.Current().Window());
	Drain(window);
	const double start = Clock().running;

	std::string text;
	for (int i = 1; text.size() < 50000 * 3; i++) {		// 約5万字
		text += "・" + std::to_string(i) + "番の議題では、現状の課題を共有し、対応方針を相談する。質問がないか、ここで一度止まって確認する。\r\n";
	}
	const Document &document = window.Current();
	document.Send(SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
	RECT outer, body;
	GetWindowRect(hwnd, &outer);
	GetClientRect(document.Window(), &body);
	SetWindowPos(hwnd, nullptr, 0, 0, outer.right - outer.left - body.right + Scale(hwnd, 420), outer.bottom - outer.top - body.bottom + Scale(hwnd, 600), SWP_NOMOVE | SWP_NOZORDER);
	Load(window, 2000);
	const double memory = Memory();
	const double idle = Load(window, 5000);

	const auto play = [hwnd] { SendMessageW(hwnd, WM_COMMAND, static_cast<WPARAM>(Command::Play), 0); };
	play();
	document.Send(SCI_SETFIRSTVISIBLELINE, 200);
	Load(window, 100);
	document.Send(SCI_SETFIRSTVISIBLELINE, 100);		// 印を3分の1の所にする。ここからは、いつも本文が動く
	const double scrolling = Load(window, 60000);
	play();

	char result[256];
	const int length = std::snprintf(result, sizeof result, "起動 %.0fミリ秒\r\nメモリー %.1fMB\r\nCPU（止まっている間） 1コアの%.2f%%\r\nCPU（文字送り中） 1コアの%.2f%%\r\n", start, memory, idle, scrolling);
	Store(output, { result, static_cast<size_t>(length) });
	document.Send(SCI_SETSAVEPOINT);		// 閉じるときに尋ねない
	PostMessageW(hwnd, WM_CLOSE, 0, 0);
}
