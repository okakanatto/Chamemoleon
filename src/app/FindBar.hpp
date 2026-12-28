#pragma once
#include "Input.hpp"
#include "Paint.hpp"
#include "core/FindLayout.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// 検索と置換の帯。入力欄とボタンだけを受け持ち、本文には触らない
class FindBar : public Part {
public:
	static constexpr int height = 36;		// 96dpiでの値
	static constexpr int tall = 68;			// 置換の段があるとき
	static constexpr size_t longest = 1000;	// 選択中の文字を検索の欄に入れる、最大の長さ。バイト

	enum class Action { Next, Previous, Replace, ReplaceAll, Close };
	struct Conditions {
		bool matchCase = false;
		bool word = false;
		bool regex = false;
		bool scope = false;		// 選択範囲
		bool operator==(const Conditions &) const = default;
	};

	// 条件の面も、ここで作る。先に作った部品より後ろ、後に作った部品より手前に重なる
	FindBar(HWND parent, const Painter &painter);
	~FindBar() override;

	// 開いてもキー入力は移さない。Focus() を呼ぶ。開き直しても、言葉と条件は残る
	void Open(bool replace);
	void Close();						// 履歴に残し、隠す。キー入力を受けていれば、本体へ返す。onAction は呼ばない
	bool IsOpen() const { return open; }
	int Height() const;					// 96dpiでの値。閉じていれば0
	void SetArea(const RECT &area);		// 帯と、その下に重ねる条件の面を出してよい範囲。画素。帯はその上端に、幅いっぱいに出す。空なら隠す
	void Focus();						// 検索の欄へ移り、中身をすべて選ぶ
	bool Focused() const;				// 帯か、その中の入力欄が、キー入力を受けている
	// 配る前のメッセージを渡す。条件の面を閉じただけで、先へ渡してはならないもの（Esc）なら true
	bool Translate(const MSG &message);

	std::string Search() const { return search.Text(); }
	std::string Replacement() const { return replacement.Text(); }
	void SetSearch(std::string_view text);				// onChange は呼ばない
	const Conditions &Checked() const { return conditions; }
	void Check(const Conditions &value);				// onChange は呼ばない
	void SetCount(std::wstring text, bool caution);		// 検索の欄の右端に出す。「3/12」か「誤り」。入りきらなければ出さない
	const std::wstring &Count() const { return count; }
	void Remember();									// 今の検索の言葉を、履歴に残す

	std::function<void()> onChange;				// 検索の言葉か条件が変わった
	std::function<void()> onReplacementChange;	// 置換の文字が変わった
	std::function<void(Action)> onAction;		// 閉じるとき以外は、言葉を履歴に残してから呼ぶ

private:
	class Panel;		// 条件を1つにまとめたボタンを押すと出る面。ここでは、条件を名前で出す

	// 押せる所。TabキーとShift+Tabは、この順に回る
	enum Control : size_t { SearchField, ReplacementField, ReplaceButton, ReplaceAllButton,
		PreviousButton, NextButton, MenuButton, MatchCase, Word, Regex, Scope, CloseButton, controlCount };

	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;
	void Arrange();
	void PlaceSearch();						// 件数の幅だけ、入力欄を縮める
	void ShowPanel(bool value);
	void DrawButton(Canvas &canvas, Control control, const D2D1_RECT_F &area, bool named = false) const;
	Control Hit(LPARAM lParam) const;		// マウスの下のもの。なければ controlCount
	std::wstring TipAt(LPARAM lParam) const override;
	bool Shown(Control control) const;
	Input *Field(Control control);			// 入力欄でなければ空
	void MoveTo(Control control);			// キー入力の相手を移す
	bool Key(Control control, WPARAM key, bool shift);	// 帯のどこにいても同じキー。使ったら true
	void Settle();							// 変換中の文字を確定する。言葉を使う前に呼ぶ
	void Press(Control control);			// ボタンを押した。本文にいたら、検索の欄へ移る
	void Act(Action action);
	void Recall(bool older);				// 履歴をたどる

	bool open = false;
	bool replacing = false;
	bool panelOpen = false;
	RECT area = {};
	Conditions conditions;
	FindLayout layout;
	std::vector<D2D1_RECT_F> areas;		// Control ごとの場所。出していないものは空
	Control focused = SearchField;		// 帯の中で、キー入力を受けている所
	WPARAM held = 0;					// ボタンの上で押している、決めるためのキー。なければ0

	std::wstring count;
	bool caution = false;
	D2D1_RECT_F countArea = {};			// 入りきらなければ空
	std::vector<std::string> history;	// 古い順。起動中だけ覚える
	size_t recalled = 0;				// 履歴の、今出しているもの。history.size() なら打ちかけの言葉
	std::string draft;					// 打ちかけの言葉

	Input search;
	Input replacement;
	std::unique_ptr<Panel> panel;
};
