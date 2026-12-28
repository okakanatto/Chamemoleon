#pragma once
#include "Paint.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

// 日本語変換の候補の一覧。標準のものは別の窓に出て、相手に映ることがあるので、出させずに、本体の中に描く。
// 選ぶのはキーだけで、押しても何も起こらない
class Candidates : public Part {
public:
	struct Page {
		std::vector<std::wstring> items;	// 1ページ分。空なら出さない
		size_t selected = 0;				// items の中の番号
		size_t first = 0;					// items の先頭が、全体の何番目か
		size_t total = 0;
		bool operator==(const Page &) const = default;
	};

	Candidates(HWND parent, const Painter &painter);
	~Candidates() override;
	static Candidates *Of(HWND editor);		// その本文か入力欄のある窓のもの。なければ空

	// 本文か入力欄に届いたメッセージを、そちらで扱う前に渡す。使い終えたら true
	bool Take(HWND editor, UINT message, WPARAM wParam, LPARAM &lParam);
	void Show(HWND editor, Page page);		// 変換している文節のすぐ下に出す。入らなければ、上に出すか、一部だけを出す
	void Follow();		// 変換中の文字が変わった後に呼ぶ。出ていれば、置き直す
	const Page &Shown() const { return page; }

	std::function<void()> onGiveUp;		// 中身を読めない日本語入力なので、標準の一覧に任せた。一覧は相手に映る

private:
	friend class DialogCandidates;
	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;

	HWND editor = nullptr;
	bool readable = false;	// 一度でも、中身を読めた
	bool blind = false;		// 変換しているのに、中身を読めないことがあった
	bool standard = false;	// 中身を読めない日本語入力なので、標準の一覧に任せている
	Page page;
	bool chosen = false;	// 変換している。打っている間の予測なら、まだどれも選ばれていない
	size_t from = 0;		// 入りきらないとき、出している最初のものの番号
	size_t rows = 0;		// 出している数
};

// ファイルを開く、保存する、フォントを選ぶ、といった標準の画面の入力欄でも、候補の一覧を、その画面の中に描く。
// その画面を出している間だけ作っておく。同時に2つは作れない
class DialogCandidates {
public:
	explicit DialogCandidates(const Candidates &body);
	~DialogCandidates();
	DialogCandidates(const DialogCandidates &) = delete;
	DialogCandidates &operator=(const DialogCandidates &) = delete;

private:
	static LRESULT CALLBACK Watch(int code, WPARAM wParam, LPARAM lParam);		// このスレッドの窓が、キー入力を受ける直前

	static inline DialogCandidates *now = nullptr;
	const Candidates &body;				// 本体のもの。中身を読めない日本語入力のときは、同じように知らせる
	std::unique_ptr<Candidates> list;	// 今いる画面のもの
	HHOOK hook = nullptr;
};
