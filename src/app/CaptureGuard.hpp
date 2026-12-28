#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <optional>

// このプロセスが出すウィンドウを、画面の共有や録画に映らないようにする。1つのプロセスに1つだけ作る。
// SetWindowDisplayAffinity を呼ぶのはここだけ。掛ける時機を誤ると、空白や黒い四角が出るため。
class CaptureGuard {
public:
	enum class Support { Ok, OldWindows, RemoteSession };
	// Ok でなければ、隠すのは必ず失敗する。
	// リモートデスクトップの中で隠すと、使っている本人の画面からも消えるので、掛けない
	static Support CheckSupport();

	// このプロセスの窓を見張り始める。必ず「見えない」から始まる。check は、隠せるかの判定。検査のときに差し替える
	explicit CaptureGuard(Support (*check)() = CheckSupport);
	~CaptureGuard();
	CaptureGuard(const CaptureGuard &) = delete;
	CaptureGuard &operator=(const CaptureGuard &) = delete;

	void PrepareMain(HWND hwnd);			// 本体の作成直後に呼ぶ
	bool Show(HWND hwnd, int command);		// 掛けてから ShowWindow する。掛けられなければ表示せずに false（理由は GetLastError）
	bool Hidden() const;					// 利用者が選んだ状態
	void SetHidden(bool value);				// 切り替えて、見えているウィンドウだけに掛け直す
	void Expose(HWND hwnd);					// 隠すのをやめ、hwnd だけを見せる。ほかの見えているウィンドウは、閉じるまで隠したままにする
	static std::optional<bool> Actual(HWND hwnd);	// Windowsから読み直した値。読めなければ空
	bool Verify(HWND hwnd);					// 読み直し、違えば1回だけ掛け直す。それでも違うか、ほかの窓を見張れなければ false

	// 本体の窓手続きの最初に呼ぶ。値が返ったら、それをそのまま返す。
	// 最小化から戻った後、手前に来たとき、画面の構成や拡大率が変わった後の Verify は、ここで済ませる
	std::optional<LRESULT> HandleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

	// 掛け損ねたとき、本体に投げるメッセージ。wParam は掛け損ねた窓、lParam はエラー番号
	enum class Seen { Hidden, Shown, Black };
	// 窓を一瞬だけ決まった色で塗り、画面を撮って、写っているかを調べる。Black は、黒い四角で写るおそれがある
	static Seen Look(HWND hwnd);
	static UINT FailedMessage();

private:
	void Check(HWND hwnd);

	HWINEVENTHOOK windowHook = nullptr;
	bool watching = false;	// 表示される窓を見張れている
	bool minimised = false;
};
