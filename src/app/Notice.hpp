#pragma once
#include "Paint.hpp"

#include <functional>
#include <vector>

// 本文に重ねる、お知らせの行、注意、ボタンの説明。どれか1つだけを、この順に優先して出す
class Notice : public Part {
public:
	static constexpr int height = 28;	// 96dpiでの値。幅が足りなければ、文を折り返し、ボタンを次の段へ送って高くする

	Notice(HWND parent, const Painter &painter, bool lasting = false);	// lasting なら、ボタンを押しても消えない。× も付けない
	void SetArea(const RECT &area);		// 出してよい範囲。画素。その上端に、幅いっぱいに出す。空なら隠す

	// 前のお知らせと入れ替える。ボタンがなければ4秒で消える。あれば、押すか × まで残る。onButton は、消した後に呼ぶ
	void Show(std::wstring text, std::vector<std::wstring> buttons = {}, std::function<void(size_t)> onButton = {});
	void Hide();						// お知らせと説明を消す。注意は残る
	void Dismiss();						// Hide と同じ。ただし、ボタンのあるお知らせは残す
	void Warn(std::wstring text);		// 注意の色で出し、前のお知らせは消す。空を渡すまで残り、後のお知らせが消えれば、また出る
	const std::wstring &Warning() const { return warning; }
	void Tip(std::wstring text);		// ボタンの説明。空なら消す。お知らせか注意が出ている間は出さない
	const std::wstring &Shown() const { return text.empty() ? warning : text; }	// 今出している文。なければ空

private:
	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;
	void Arrange();
	bool Closable() const { return !lasting && !buttons.empty(); }

	const bool lasting;
	std::wstring text;		// お知らせか説明。空なら出していない
	bool tip = false;
	std::wstring warning;
	std::vector<std::wstring> buttons;
	std::function<void(size_t)> onButton;
	RECT area = {};
	D2D1_RECT_F textArea = {};
	std::vector<D2D1_RECT_F> buttonAreas;	// × があれば、最後に足す
};
