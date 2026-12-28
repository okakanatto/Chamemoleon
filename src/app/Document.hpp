#pragma once
#include "Editor.hpp"
#include "File.hpp"
#include "core/TextCodec.hpp"

#include <optional>
#include <string>
#include <string_view>

struct SCNotification;

// すべてのタブに共通の見え方
struct View {
	int size = 100;				// 文字サイズ（%）。100で11pt
	bool wrap = true;
	bool lineNumbers = true;
	bool symbols = false;		// 空白、タブ、全角の空白、改行を、記号で見せる
	bool cue = false;			// 最前面にして、見ながら話している。行番号と現在行の色を出さず、マウスの形は、相手から見えても目立たない矢印にする
	BodyFont font = {};
	bool operator==(const View &) const = default;
};

// 1ファイル分の本文（Scintillaの窓1つ）と状態、読み書き。最初は空の無題。
// 失敗は、Windowsのエラー番号で返す。知らせるのは呼び出し側
class Document {
public:
	static constexpr int matchIndicator = 8;	// 検索の一致を塗る、Scintillaのインジケーターの番号
	static constexpr int currentIndicator = 9;	// 今の一致。上に重なる

	explicit Document(HWND parent);				// 作った時点では隠れている
	~Document();
	Document(const Document &) = delete;
	Document &operator=(const Document &) = delete;

	HWND Window() const { return hwnd; }		// 作れなかったか、本体と一緒に消えた後は空
	LRESULT Send(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const;	// Scintillaのメッセージを送る
	// 本体に届いた WM_NOTIFY のうち、この窓からのものを渡す。未保存の印、行と桁、上書きの表示が変わりうるなら true
	bool Notify(const SCNotification &notification);

	// どちらも、読んでいた所を見失わない
	void Place(const RECT &area);				// 本体の中での位置。画素。空なら隠す。重なりの順は変えない
	void SetView(const View &view);

	// その文字のある、見た目の行を、窓の上端に出す。left は、折り返さないときに、横にずらす幅。画素
	void SetTop(size_t position, LRESULT left);

	// 変換中の文字があれば、確定する。残したまま本文や選択を変えると、確定したときに、変えたものが消えるか、違う所に入る
	void Settle() const;

	// path は絶対パス。encoding が空なら判別する。今の中身と入れ替え、元に戻す履歴も消す。
	// 失敗したら何も変えない。ただし、入れ替えの途中でメモリーが足りなくなったら、空の無題になる
	DWORD Open(const std::wstring &path, std::optional<codec::Encoding> encoding = std::nullopt);
	void SetPath(const std::wstring &path);		// まだないファイルの名前を、空の無題に付ける
	// 書き換える途中でメモリーが足りなくなると、本文は壊れ、もう書けない。作り直して、中身を text にする。元に戻す履歴は消える
	void Refill(std::string_view text);

	struct Saved : Stored {
		int missing = 0;			// その文字コードで表せない文字の数。0でなければ、何も書いていない
		size_t first = 0;			// その最初の位置。GoTo に渡す
		bool Ok() const { return error == ERROR_SUCCESS && missing == 0; }
	};
	// path は絶対パス。format.eol が今と違えば、改行をすべてそろえる。
	// 成功したら Path と Format もこれに変わり、未保存でなくなる。失敗したら、本文も状態も変えない
	Saved Save(const std::wstring &path, const codec::Format &format);

	const std::wstring &Path() const { return path; }	// 無題なら空
	const Stamp &Seen() const { return seen; }			// 最後に読み書きしたときの、ファイルの日時と大きさ
	void SetSeen(const Stamp &value) { seen = value; }	// それより後の変更を、知った上でこのまま使うとき
	bool Lost() const { return lost; }					// ファイルがなくなったと、もう知らせた
	void SetLost(bool value) { lost = value; }
	std::wstring Name() const;							// ファイル名か「無題」
	const codec::Format &Format() const { return format; }
	bool Exact() const { return exact; }	// false なら、文字コードを判別できず、読み取り専用。Save は必ず失敗する
	bool Plain() const;						// 英数字と記号だけで、どの文字コードで書いても同じ
	bool Modified() const;					// 未保存の変更がある。空の無題は、いつも false
	bool Blank() const;						// 何も書いていない無題。ファイルを開くときに使ってよい
	// リンク、短い名前、大文字と小文字の違いをたどった、本当の場所。なければ空。ファイルに触るので、遅いことがある
	static std::wstring RealPath(const std::wstring &path);
	bool IsFile(const std::wstring &path, const std::wstring &real) const;	// 同じファイルか。real は path の RealPath

	int Line() const;						// カーソルのある行。1から数える
	int Column() const;						// 桁。1から数える
	bool Overtype() const;
	void GoToLine(int line);				// 1から数えた行へ。範囲の外なら、端の行へ
	// 0から数えた行の、前か後で、いちばん近い見出し。なければ -1。見出しは、.txt、.md、無題の本文の、「# 」で始まる行
	int FindHeading(int line, bool forward) const;
	void BringCaret(int line);				// カーソルが窓の外なら、0から数えた行の先頭へ移す。窓は動かさない
	void GoTo(size_t position);				// その位置の1文字を選んで見せる

private:
	// 窓の上端にある行。part は、折り返した行の中での割合
	struct Reading {
		int top = 0;
		int line = 0;
		double part = 0;
	};

	static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
	void Reset();							// 空の無題にする
	void Renew();							// 本文を空のものに替える。名前と書き方は変えない
	Reading Mark() const;
	void Restore(const Reading &mark);		// 折り返しが変わった後で、Mark した所へ戻す
	bool FinishWrap() const;				// 折り返しの計算を終わらせる。長い本文では、待たずに false
	void Select(LRESULT start, LRESULT end);
	void ApplyStyle();						// 文字、行の高さ、左の余白、現在行の色、記号
	void Rename(const std::wstring &path);
	bool HasHeadings() const;				// 見出しを使う種類の本文か
	void StyleHeadings(LRESULT end);		// その位置まで、見出しを太字にする。長い本文では、しない
	bool LineNumbers() const { return view.lineNumbers && !view.cue; }
	void FitLineNumbers();
	void SetEol(codec::Eol eol);
	void KeepIndent();
	bool Indent(bool forward);				// 選んだ行の字下げを、1段足すか取る。1行の中で足すときは、何もせずに false
	std::string Range(LRESULT start, LRESULT end) const;

	HWND hwnd = nullptr;
	WNDPROC original = nullptr;				// Scintillaの窓手続き
	View view;
	Reading reading;						// 最後に戻した所
	std::wstring path;
	Stamp seen;
	bool lost = false;
	std::wstring real;						// path の RealPath。開いたときか、保存したときのもの
	codec::Format format;
	bool exact = true;
};
