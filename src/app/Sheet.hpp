#pragma once
#include "Input.hpp"
#include "Paint.hpp"

#include <functional>
#include <optional>
#include <vector>

// 本文に重ねる面。確認と、番号の入力に使う
class Sheet : public Part {
public:
	struct Content {
		std::wstring text;						// 長ければ折り返す
		std::vector<std::wstring> names = {};	// 続けて1行ずつ出す。長ければ真ん中を省く
		bool number = false;					// 数字の入力欄を付ける
		std::vector<std::wstring> buttons = {};	// 左から。入りきらなければ次の段へ送る
		std::optional<size_t> enter = {};		// Enterで決まるボタン。入力欄からも決まる。ほかのボタンにいるときは決まらない
	};
	static constexpr int cancelled = -1;
	// 面を閉じた後に呼ぶ。button は押したボタンの番号か cancelled。number は入力欄の中身
	using Done = std::function<void(int button, const std::wstring &number)>;

	Sheet(HWND parent, const Painter &painter);
	void SetArea(const RECT &area);		// 出してよい範囲。画素。その上端に、幅いっぱいに出す
	void Open(Content content, Done done);	// キー入力を受け取る。前の面が残っていれば、取りやめてから開く
	void Cancel();						// 開いていれば閉じ、cancelled を返す。Esc と同じ
	bool IsOpen() const;
	const std::wstring &Text() const { return content.text; }

private:
	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;
	void Arrange();
	bool Key(UINT message, WPARAM key, LPARAM lParam);	// 面と入力欄で同じ。使ったら true
	void Focus(size_t index);
	void Finish(int button);

	Content content;
	Done done;
	bool open = false;
	RECT area = {};
	size_t focused = 0;						// 今いるボタン。content.buttons.size() なら入力欄
	WPARAM held = 0;						// 押している、決めるためのキー。なければ0

	D2D1_RECT_F textArea = {};
	std::vector<D2D1_RECT_F> nameAreas;		// 高さが足りなければ、names より少ない
	std::vector<D2D1_RECT_F> buttonAreas;
	D2D1_RECT_F inputArea = {};

	Input input;		// 最後に置く。消えていく間の知らせを、ほかがまだあるうちに受ける
};
