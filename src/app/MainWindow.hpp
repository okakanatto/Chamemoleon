#pragma once
#include "Candidates.hpp"
#include "CaptureGuard.hpp"
#include "Document.hpp"
#include "FindBar.hpp"
#include "Finder.hpp"
#include "Notice.hpp"
#include "Panel.hpp"
#include "Scroller.hpp"
#include "Settings.hpp"
#include "Sheet.hpp"
#include "StatusBar.hpp"
#include "TabBar.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// メニューとキーの命令。WM_COMMAND の番号に使う
enum class Command : WORD {
	New = 100, NewWindow, Open, ClearRecent, Save, SaveAs, ReopenUtf8, ReopenUtf16, ReopenShiftJis, Exit,
	NextTab, PreviousTab, CloseTab,
	Undo, Cut, Copy, Paste, SelectAll,
	Find, Replace, FindNext, FindPrevious, GoToLine,
	Wrap, LineNumbers, StatusBar, Symbols, ResetSize, Font, ThemeWindows, ThemeLight, ThemeDark,
	Pin, Menu, Look, Keys, About,
	Play, Slower, Faster, PreviousHeading, NextHeading, Top, Minimize,		// Settings::Shortcut と同じ並び
	Recent = 1000,		// ここから後ろは、最近使ったファイルの番号
};

// 本体の窓。配置、タブ、ファイル操作、検索と置換、キー、メニュー、閉じるときの確認
class MainWindow {
public:
	// 空の無題を1つ持って始まる。まだ出さない。file は設定ファイルの場所で、空なら読み書きしない。extended は、窓に足す拡張スタイル
	MainWindow(HINSTANCE instance, CaptureGuard &guard, std::wstring file = {}, DWORD extended = 0);
	~MainWindow();
	MainWindow(const MainWindow &) = delete;
	MainWindow &operator=(const MainWindow &) = delete;

	HWND Window() const { return hwnd; }	// 作れなかったか、閉じた後は空
	void Show(int command);					// 相手から隠せなければ、本文の代わりに、開くかどうかを尋ねる
	bool Translate(MSG &message);			// 配る前のメッセージを渡す。使い終えたら true。届け先を変えることもある
	void Open(const std::vector<std::wstring> &paths);	// まだないファイルは、その名前の新規にする
	// ほかのChamemoleonの窓に、ファイルを開かせる。最前面にしている窓には渡さない。渡せる窓がなければ false
	static bool HandOver(const std::vector<std::wstring> &paths);

	size_t Count() const { return documents.size(); }
	Document &Current() const { return *documents[current]; }

private:
	static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam);
	void Notify(const SCNotification &notification);	// 本文からの知らせ
	void Run(Command command);
	// ほかの窓から、ファイルを受け取れる。相手から見える窓で、開いたばかりのファイルを見せない
	bool Accepts() const { return !pinned && !covered && guard.Hidden() && IsWindowEnabled(hwnd); }
	bool Receive(const COPYDATASTRUCT &data);

	int PanelBottom() const;	// 上から並ぶ、パネル、タブの段、検索と置換の帯の下端。画素
	int TabsBottom() const;
	int BarsBottom() const;
	RECT BodyArea() const;
	RECT MarkArea() const;		// 文字送り中の印を出す列。本文の左の余白
	bool StatusShown() const { return settings.statusBar && !pinned && !covered; }
	void Erase(HDC dc) const;	// 部品のない所を塗る
	void Layout();		// 部品と今の本文を、窓の大きさに合わせて置き、パネルに今の状態を映す
	void Refresh();		// タブの段とステータスバーに、今の状態を映す
	bool ShowState();	// パネルに今の状態を映す。相手から見えるかは、読み直す。それが変わったら true
	void ApplyTheme();	// 今の配色で、全部を描き直す
	void ApplyView();	// 見え方の設定を、今の本文、窓の透明度、パネルに当てる
	void Turn(Panel::Dial dial, int value);		// 速さ、文字サイズ、透明度を変える
	void Pin(bool on);	// 最前面を切り替える。普段の編集と、見ながら話すときとで、場所、大きさ、見え方も切り替わる
	void Listen(bool on);	// ほかのアプリを使っている間も、キーを受ける
	void Play();		// 文字送りを始めるか、止める
	void GoToTop(int line);		// 0から数えた行を、本文の上端に出す。文字送り中なら、そこから読む
	void Minimize();	// 最小化するか、元に戻す。どちらも、使っているアプリから、キー入力を奪わない
	void GoToHeading(bool forward);		// 見出しが1つもなければ、3行動く
	void ShowKeys();
	Settings::Mode &Mode() { return pinned ? settings.cue : settings.edit; }
	void Remember();	// 今の場所と大きさを、設定に入れる
	void SaveSettings();
	void AskFont();
	void Protect();		// 相手から見えないようにする。できなければ Cover
	void Cover();		// 本文、ファイル名、検索の言葉を画面から外し、消し終えてから、相手から見える状態にして、開くかを尋ねる
	void Uncover();		// 外したものを戻す
	void OpenSheet(Sheet::Content content, Sheet::Done done);	// 閉じたら、キー入力を、元の所へ戻す
	void Raise();		// 面かメニューを出す間、手前にする。もうしていれば、そのまま
	void GiveBack();	// 面が残っていなければ、手前だったアプリへ、キー入力を返す
	void ShowMenu();
	void ShowEditMenu(POINT screen);
	void Track(HMENU menu, POINT screen);	// 出して、選ばれるか閉じるまで待ち、片付ける

	size_t Index(const Document &document) const;
	bool Add();						// 空の無題を右端に足して、そこへ移る
	void Select(size_t index);
	void Remove(size_t index);		// 確かめずに閉じる。最後の1つなら、空の無題にする
	void CloseTab(size_t index);
	void CloseAll();
	// 未保存のものがあれば確かめ、選んだとおりに保存してから close を呼ぶ。やめたか、保存できなければ呼ばない
	void ConfirmClose(std::vector<Document *> closing, std::function<void()> close);

	void AskOpen();
	void OpenRecent(size_t index);
	void OpenWindow();		// 新しい窓を、別のプロセスで出す
	DWORD OpenFile(const std::wstring &path);	// 絶対パス。失敗は、Windowsのエラー番号で返す
	bool Save(Document &document);		// 無題なら SaveAs と同じ。保存できなければ、知らせて false
	bool SaveAs(Document &document);
	bool SaveTo(Document &document, const std::wstring &path, const codec::Format &format);
	void Reopen(codec::Encoding encoding);
	void CheckFile();		// 今のファイルを、ほかのソフトが変えたかを調べ始める。遅いことがあるので、別のスレッドで行い、終わったら Compare を呼ぶ
	struct Checked {
		HWND window = nullptr;		// 知らせる先
		std::wstring path;
		Stamp seen;			// 調べ始めたときに、覚えていたもの
		std::optional<Stamp> stamp = {};
	};
	void Compare(const Checked &now);
	void AskChanged(std::function<void()> keep);	// 読み直すか、このまま使うかを尋ねる。このままなら keep を呼ぶ
	bool Reload();			// 読んでいた行は保つ。未保存の変更は消える
	void TellReadOnly();
	void AskLine();
	void ShowAbout();

	void OpenFind(bool replace);		// 帯を開き、検索の欄へ移る。本文で選んでいる所を、検索の言葉か、選択範囲にする
	void CloseFind();
	void Search();						// 帯の言葉か条件が変わった。探し直し、最初の一致へ移る。「選択範囲」をオフにしたときは、移らない
	void FindNext(bool forward);
	void Replace(bool all);
	void Tell(const Finder::Result &result, bool forward);	// 移れたか、失敗したかを知らせる。知らせが、移った先を隠すなら出さない
	void Forget();						// 前の結果の知らせを消す。式の誤りの理由は、直すまで残す
	void ShowCount();					// 件数と、「選択範囲」のオンとオフを、帯に映す

	CaptureGuard &guard;
	HWND hwnd = nullptr;
	HACCEL keys = nullptr;
	Painter painter;
	// 先に作ったものほど、手前に重なる
	Candidates candidates;
	Sheet sheet;
	Panel panel;
	FindBar findBar;
	Notice notice;
	Notice curtain;		// 相手から隠せない間、本文の代わりに出す
	TabBar tabBar;
	StatusBar statusBar;
	Scroller scroller;		// いつも今の本文を流す
	std::vector<std::unique_ptr<Document>> documents;	// いつも1つ以上
	size_t current = 0;
	Finder finder;			// いつも今の本文が相手
	std::optional<LRESULT> replaced;	// 置き換える前の、元に戻す履歴の番号。置き換えた後に、本文か、帯の言葉か条件か、タブを変えたら空
	std::optional<Front> front;		// 面かメニューを出している
	HWND resume = nullptr;	// ほかの窓か面に移る前に、キー入力を受けていた所。帯の中でなければ空
	const std::wstring file;	// 設定ファイル
	std::vector<std::wstring> recent;	// メニューに出した、最近使ったファイル
	Settings settings;		// 見え方は、今のタブにだけ当てる。ほかのタブには、切り替えたときに当てる
	Settings saved;			// 最後に読み書きしたもの
	BodyFont font;
	bool pinned = false;	// 最前面にしている。見ながら話しているとみなす
	bool maximized[2] = {};	// 切り替える前に最大化していたか。普段の編集と、最前面
	bool covered = false;	// 相手から隠せないので、本文を出していない
	bool heard[Settings::shortcutCount] = {};	// Listen で受けられたか。ほかのアプリが使っていると、受けられない
	Checked *pending = nullptr;	// CheckFile の結果を待っている
	bool repeated = false;	// キーを押し続けて、続けて届いたもの
};
