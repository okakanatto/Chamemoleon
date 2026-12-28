#pragma once
#include "Paint.hpp"
#include "core/PanelLayout.hpp"
#include "core/Slider.hpp"

#include <array>
#include <functional>
#include <vector>

// 操作パネル。幅が足りなければ、スライダーを、下に重ねる「調整」の面へ移す。
// 相手から見えるかどうかは、並べた2つの目で示す。塗ってあるほうが、今の状態。見える間は、パネルごと色を変える
class Panel : public Part {
public:
	static constexpr int height = static_cast<int>(PanelLayout::height);	// 96dpiでの値。「調整」の面は含まない

	enum Button : size_t { MenuButton, HideEye, ShowEye, PinButton, PlayButton, TopButton, AdjustButton, buttonCount };
	enum Dial : size_t { Speed, Size, Transparency, dialCount };	// スライダー
	struct State {
		bool hidden = true;		// 相手から見えない
		bool pinned = false;	// 最前面
		bool playing = false;	// 文字送り中
		std::array<int, dialCount> values = { 300, 100, 0 };
	};

	Panel(HWND parent, const Painter &painter);
	void SetArea(const RECT &area);		// パネルと「調整」の面を出してよい範囲。画素。その上端に、幅いっぱいに出す。空なら隠す
	void SetKeys(const std::wstring &toPlay, const std::wstring &toTop);	// 説明に添えるキーの名前
	bool Set(const State &value);		// 映すだけで、onPress などは呼ばない。相手から見えるかが変わったら true
	void Roll(Dial dial, int delta);	// ホイールを回した分だけ動かす
	// 配る前のメッセージを渡す。「調整」の面を閉じただけで、先へ渡してはならないもの（Esc）なら true
	bool Translate(const MSG &message);

	std::function<void(Button)> onPress;			// 「調整」は、自分で開け閉めする。目は、今の状態でないほうだけ
	std::function<void(Dial, int value)> onTurn;	// スライダーを動かした

private:
	struct Track {
		Dial dial;
		D2D1_RECT_F area;		// 名前から値まで
		float left;				// 溝
		float right;
	};

	void Draw(Canvas &canvas) override;
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override;
	std::wstring TipAt(LPARAM lParam) const override;
	void Arrange();
	void Open(bool value);						// 「調整」の面
	void DrawEyes(Canvas &canvas) const;
	void DrawTrack(Canvas &canvas, const Track &track) const;
	float Knob(const Track &track) const;		// つまみの真ん中
	size_t TrackAt(float x, float y) const;		// そこを押すと動かせるもの。なければ tracks.size()
	void Turn(Dial dial, int value);

	PanelLayout::Widths widths;
	PanelLayout layout;
	State state;
	std::wstring playKey;
	std::wstring topKey;
	RECT area = {};
	bool open = false;							// 「調整」の面を出している
	std::vector<D2D1_RECT_F> buttons;			// Button ごとの場所。出していないものは空
	std::vector<Track> tracks;
	size_t held = static_cast<size_t>(-1);		// つまんでいるもの
	float grip = 0;								// つまみの真ん中と、押した所のずれ
	int wheel = 0;								// ホイールの、1段に満たない分
};
