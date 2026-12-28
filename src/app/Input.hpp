#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <string>
#include <string_view>

struct SCNotification;

// 1行の入力欄。変換中の文字も、別の窓を出さずに欄の中へ描くよう、本文と同じ部品（Scintilla）を使う。
// 枠は、置く側が描く
class Input {
public:
	explicit Input(HWND parent, size_t digits = 0);	// 作った時点では隠れている。digits が0でなければ、その桁数までの数字だけを受け付ける
	~Input();
	Input(const Input &) = delete;
	Input &operator=(const Input &) = delete;

	HWND Window() const { return hwnd; }	// 作れなかったか、親と一緒に消えた後は空
	void Place(const RECT &area);			// 親の中での位置。画素。文字は上下の中央に置く。空なら隠す
	std::string Text() const;				// UTF-8。改行は含まない
	void SetText(std::string_view text);	// 改行から後ろは捨てる。onChange は呼ばない。元に戻す履歴は消す
	void SelectAll();
	void Settle();							// 変換中の文字があれば、確定する
	bool Focused() const;
	void Notify(const SCNotification &notification);	// 親に届いた WM_NOTIFY のうち、この窓からのものを渡す

	std::function<void()> onChange;						// 中身が変わった。変換中は、確定するか、やめるまで呼ばない
	std::function<void()> onFocus;						// キー入力を受け取ったか、失った
	std::function<bool(WPARAM key, LPARAM lParam)> onKey;	// 押されたキー。WM_KEYDOWN のまま渡す。使ったら true を返す。Ctrl や Alt と一緒のものと、変換に使われたものは来ない

private:
	static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam);
	LRESULT Send(UINT message, WPARAM wParam = 0, LPARAM lParam = 0) const;
	void ApplyStyle();
	void Paste();
	void Reveal();				// カーソルを見せる。右に空きがあれば、左に隠れた文字を戻す

	const size_t digits;
	HWND hwnd = nullptr;
	WNDPROC original = nullptr;
	RECT area = {};
	int depth = 0;				// メッセージの処理の、入れ子の深さ
	bool changed = false;		// まだ onChange を呼んでいない変更がある
	bool composing = false;		// 変換中
};
