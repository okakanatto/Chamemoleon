#pragma once
#include "Document.hpp"
#include "Paint.hpp"
#include "core/AutoScroll.hpp"

#include <functional>

// 文字送り。本文を時間に合わせて流し、今読む行の左に印を出す。
// 流している間に、幅や文字サイズを変えても、利用者が動かしても、そこから続ける
class Scroller : public Part {
public:
	static constexpr int width = 12;		// 印を出す列の幅。96dpiでの値
	Scroller(HWND parent, const Painter &painter);
	void SetArea(const RECT &area);			// 印を出す列。画素。流していない間は出さない。本文の幅か文字サイズを変えた後にも呼ぶ
	void SetSpeed(int value) { speed = value; }		// 1分あたりの文字数
	// 止めた行が、窓の上から3分の1までに残っていれば、そこから。なければ、窓のいちばん上の行から。末尾まで流した後なら、先頭から
	void Start(Document &document);
	void Stop();							// 近い方の行にそろえて止める。止めた行は覚えておく
	void Forget();							// 止めて、止めた行も忘れる。本文がなくなるか、ほかのものに替わる前に、必ず呼ぶ
	void Notify(const SCNotification &notification);	// 本体に届いた WM_NOTIFY を渡す。本文を書き換えようとしていたら、止める
	bool Running() const { return running; }
	int Line() const;						// 今読む行か、止めた行。0から数えた、折り返す前の番号。止めた後に、大きく動かしていれば -1
	void Jump(int line);					// その行を上端に出し、そこから読む。流している間だけ

	std::function<void()> onStop;			// 末尾まで流したときも

private:
	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;
	void Tick();
	void Follow();							// 本文の側で動いた分に、scroll を合わせる
	void Apply();							// scroll の位置を、本文と印に当てる
	double Visible() const;					// 窓に入る行の数
	double Rows() const;					// 見た目の行の総数
	double Row(int line, double part) const;	// 折り返す前の行と、その中の割合から、見た目の行へ
	int Top() const;						// 窓のいちばん上の行
	bool Stays() const;						// 今読む行が、窓の上から3分の1までにある

	Document *document = nullptr;			// 流している本文。止めた後も、Forget までは覚えておく
	bool running = false;
	bool finished = false;					// 末尾まで流して止まった
	AutoScroll scroll;
	int speed = 300;
	double letters = 0;						// 空白と改行を除いた文字の数
	double time = 0;						// 最後に進めたとき。秒
	int first = 0;							// 本文に出した、いちばん上の行
	int shift = 0;							// 1行に満たないずれ。画素
	int mark = 0;							// 印の高さ。画素
	int line = 0;							// 今読む行と、その中の割合。折り返しが変わると、見た目の行の番号も変わる
	double part = 0;
	RECT area = {};
};
