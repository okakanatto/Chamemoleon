#include "app/CaptureGuard.hpp"
#include "app/MainWindow.hpp"
#include "app/Measure.hpp"

#include <windows.h>
#include <ole2.h>
#include <shobjidl.h>
#ifdef __MINGW32__
// mingwの werapi.h は定義が足りず、読み込めない
extern "C" HRESULT WINAPI WerSetFlags(DWORD flags);
constexpr DWORD WER_FAULT_REPORTING_FLAG_NOHEAP = 1;
#else
#include <werapi.h>
#endif

#include <Scintilla.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace {

int Fail(const wchar_t *text) {
	MessageBoxW(nullptr, text, L"Chamemoleon", MB_OK | MB_ICONWARNING);
	return 1;
}

int Run(HINSTANCE instance, int command, const std::vector<std::wstring> &files, bool smoke, const std::wstring &output, std::optional<Exclusive> &starting) {
	CaptureGuard guard;
	MainWindow window(instance, guard, smoke || !output.empty() ? std::wstring() : Settings::Path());
	if (!window.Window()) {
		return smoke ? 1 : Fail(L"起動できませんでした");
	}
	window.Open(files);
	window.Show(command);
	starting.reset();
	if (smoke) {
		RedrawWindow(window.Window(), nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
		PostMessageW(window.Window(), WM_CLOSE, 0, 0);
	} else if (!output.empty()) {
		Measure(window, output);
	}

	MSG message;
	while (GetMessageW(&message, nullptr, 0, 0) > 0) {
		if (!window.Translate(message)) {
			TranslateMessage(&message);
			DispatchMessageW(&message);
		}
	}
	return static_cast<int>(message.wParam);
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int command) {
	// 同じフォルダーに置かれた偽のDLLを読み込まない
	SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS);
	// 異常終了の報告に、本文を含めない
	WerSetFlags(WER_FAULT_REPORTING_FLAG_NOHEAP);
	// エクスプローラーから開いたファイルの名前は、Windowsがexeの履歴に付ける。
	// タスクバーの右クリックで出る一覧に並ばないよう、窓を別のIDにして、その履歴と切り離す
	SetCurrentProcessExplicitAppUserModelID(L"Chamemoleon.Editor");

	// /smoke は、起動して描けるかを確かめる自動検査用
	std::vector<std::wstring> arguments(__wargv + 1, __wargv + __argc);
	const bool smoke = std::erase(arguments, L"/smoke") > 0;
	// --measure 出力先 は、重さを測って書き出し、終わる
	std::wstring output;
	if (arguments.size() == 2 && arguments[0] == L"--measure") {
		output = arguments[1];
		arguments.clear();
	}
	// /new は、必ず新しい窓を出す
	const bool alone = std::erase(arguments, L"/new") > 0 || smoke || arguments.empty();
	// 複数のファイルを選んで開くと、ファイルの数だけ起動される。先のものが窓を出すまで待って、そこへ渡す
	std::optional<Exclusive> starting;
	if (!alone) {
		starting.emplace(L"Chamemoleon.Start");
		if (MainWindow::HandOver(arguments)) {
			return 0;
		}
	}
	if (FAILED(OleInitialize(nullptr)) || !Scintilla_RegisterClasses(instance)) {
		return smoke ? 1 : Fail(L"起動できませんでした");
	}
	const int result = Run(instance, smoke ? SW_SHOWNOACTIVATE : command, arguments, smoke, output, starting);
	Scintilla_ReleaseResources();
	OleUninitialize();
	return result;
}
