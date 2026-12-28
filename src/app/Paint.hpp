#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// 画面の色。0xRRGGBB。初めの値は、明るい配色
struct Colors {
	uint32_t panel = 0xEEF0F2;			// パネル、帯、面、お知らせの行
	uint32_t bar = 0xF7F8F9;			// タブの段、ステータスバー
	uint32_t button = 0xFFFFFF;
	uint32_t line = 0xD9DDE2;			// 境目の線
	uint32_t track = 0xC3C9D1;			// スライダーの溝、入力欄の枠
	uint32_t text = 0x1B1F24;
	uint32_t subText = 0x5A636E;		// 補助の文字
	uint32_t caution = 0x8A5A00;		// 注意の文字
	uint32_t on = 0x1B1F24;				// オンのボタン
	uint32_t onText = 0xFFFFFF;
	uint32_t hidden = 0x12705A;			// 見えない
	uint32_t visible = 0xC4320A;		// 見える
	uint32_t shareIcon = 0xFFFFFF;		// 上の2つに載せる文字とアイコン
	uint32_t body = 0xFFFFFF;			// 本文、入力欄の地
	uint32_t selection = 0xCCE0F7;
	uint32_t match = 0xFFE58A;			// 検索の一致
	uint32_t currentMatch = 0xFFB84D;
	uint32_t currentLine = 0xF4F6F8;
	uint32_t symbol = 0x96A5B9;			// 空白と改行の記号
};
inline constexpr Colors darkColors = { 0x24272B, 0x1F2225, 0x30343A, 0x383D43, 0x4A5159, 0xECEFF2, 0xA3ACB7, 0xF2B84B, 0xECEFF2, 0x1B1F24,
	0x1F7F66, 0xC4320A, 0xFFFFFF, 0x1B1D20, 0x2F4F75, 0x5C4B12, 0x8F5A00, 0x25282C, 0x5F6B78 };
inline Colors colors;		// 今の配色。変えるのは UseColors だけ
inline bool dark = false;
bool UseColors(std::optional<bool> dark);	// 暗い配色にするか。空なら、Windowsの設定に合わせる。変わったら true。描き直すのは、呼んだ側
// 相手から見える間の、パネルの色。暗い配色でも同じ
inline constexpr Colors shownColors = [] {
	Colors shown;
	shown.panel = shown.button = shown.onText = shown.visible;
	shown.text = shown.subText = shown.on = shown.shareIcon;
	shown.line = 0xE4A391;
	shown.track = 0xDC846C;
	return shown;
}();

// GDIとScintillaに渡す色。赤と青の並びが逆
constexpr COLORREF Bgr(uint32_t rgb) {
	return (rgb & 0xFF) << 16 | (rgb & 0xFF00) | rgb >> 16;
}

// 96dpiでの長さを画素に直す
inline int Scale(HWND hwnd, int length) {
	return MulDiv(length, static_cast<int>(GetDpiForWindow(hwnd)), 96);
}

// 96dpiでの場所を画素に直す
inline RECT Pixels(HWND hwnd, const D2D1_RECT_F &area) {
	const auto scaled = [scale = static_cast<float>(GetDpiForWindow(hwnd)) / 96](float length) { return std::lround(length * scale); };
	return { scaled(area.left), scaled(area.top), scaled(area.right), scaled(area.bottom) };
}

// 画素を96dpiでの長さに直す
inline float Unscale(HWND hwnd, int pixels) {
	return static_cast<float>(pixels) * 96 / static_cast<float>(GetDpiForWindow(hwnd));
}

inline bool Topmost(HWND hwnd) {
	return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

// マウスで押したか。面の外側を押したら閉じるために使う
constexpr bool IsPress(UINT message) {
	return message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN || message == WM_NCLBUTTONDOWN || message == WM_NCRBUTTONDOWN;
}

// 消えるまで、本体を手前にする。手前にないと、メニューは、ほかのアプリを押しても閉じず、面には、キーが届かない。
// 最前面の間は、消えるときに、キー入力の相手が変わっていないか、もうなければ、手前だった窓へ返す
class Front {
public:
	explicit Front(HWND window);
	~Front();
	Front(const Front &) = delete;
	Front &operator=(const Front &) = delete;

private:
	const HWND own;
	const HWND before;
	HWND focus = nullptr;	// 手前にした直後の、キー入力の相手
};

// 部品を描く道具。本体が1つ持ち、すべての部品で使い回す。長さはすべて96dpiでの値
class Painter {
public:
	Painter();
	bool Ready() const;		// false なら、この環境では描けない

	float Width(std::wstring_view text) const;					// 1行で描いたときの幅
	float Height(std::wstring_view text, float width) const;	// width で折り返したときの高さ
	// width に収まらない名前の真ん中を「…」にする。末尾と拡張子を残す
	std::wstring MenuName(std::wstring_view name) const;		// メニューに出す、ファイルの名前か場所。長ければ真ん中を省く
	std::wstring Shorten(std::wstring_view name, float width) const;
	// ボタンを area の左上から並べる。右に入りきらなければ次の段へ送る。段とボタンの間は gap
	std::vector<D2D1_RECT_F> Buttons(const std::vector<std::wstring> &texts, const D2D1_RECT_F &area, float height, float gap) const;

private:
	friend class Canvas;
	bool CreateTarget() const;
	Microsoft::WRL::ComPtr<IDWriteTextLayout> Layout(std::wstring_view text, float width) const;	// width で折り返す

	Microsoft::WRL::ComPtr<ID2D1Factory> factory;
	Microsoft::WRL::ComPtr<ID2D1StrokeStyle> round;		// 端の丸い線
	Microsoft::WRL::ComPtr<ID2D1PathGeometry> eye;		// 目の輪郭
	Microsoft::WRL::ComPtr<ID2D1PathGeometry> triangle;	// 文字送りを始める印
	mutable Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target;		// 描くたびに、相手の窓へつなぎ直す。使えなくなったら作り直す
	Microsoft::WRL::ComPtr<IDWriteFactory> writer;
	Microsoft::WRL::ComPtr<IDWriteTextFormat> font;
};

enum class Icon { Close, Down, Up, Eye, EyeOff, Menu, Pin, Play, Pause, ToTop, Adjust, Case, Word, Regex, Scope, Replace };
enum class Look { Normal, On, Flat };	// ボタンの見た目。Flat は、枠も地もない

// WM_PAINT 1回分の描画。作ると BeginPaint、消えると EndPaint まで行う。座標は96dpiでの値。
// 塗りと枠は、拡大率によらずにじまないよう、画素の境目にそろえる
class Canvas {
public:
	Canvas(const Painter &painter, HWND hwnd);
	~Canvas();
	Canvas(const Canvas &) = delete;
	Canvas &operator=(const Canvas &) = delete;

	const Colors *tones = &colors;		// ボタンの色の組

	bool Ready() const { return brush != nullptr; }		// false なら、ほかを呼んではならない
	D2D1_SIZE_F Size() const;
	void Zoom(float factor);	// この後のものを、左上を中心に大きくして描く。1で戻す
	void Fill(const D2D1_RECT_F &area, uint32_t color, float radius = 0);
	void Frame(const D2D1_RECT_F &area, uint32_t color, float radius = 0, float thickness = 1);	// area の内側に描く
	void TopLine(uint32_t color);		// 幅いっぱいの、上端の線
	void BottomLine(uint32_t color);
	void Text(std::wstring_view text, const D2D1_RECT_F &area, uint32_t color,
		DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);	// 1行。上下は中央。はみ出した分は切る
	void Paragraph(std::wstring_view text, const D2D1_RECT_F &area, uint32_t color);	// area の上端から、幅で折り返す
	void Draw(Icon icon, D2D1_POINT_2F leftTop, uint32_t color, uint32_t ground = 0);	// 大きさは16、目は18。目の斜線の脇は、ground で抜く
	void Button(std::wstring_view text, const D2D1_RECT_F &area, bool focused, Look look = Look::Normal);
	void Button(Icon icon, const D2D1_RECT_F &area, bool focused, Look look = Look::Normal);

private:
	void Plate(const D2D1_RECT_F &area, bool focused, Look look);	// ボタンの地と枠
	float Snap(float length) const;			// いちばん近い画素の境目
	float Thickness(float length) const;	// 線の太さ。1画素より細くしない
	void Use(uint32_t color);

	const Painter &painter;
	HWND hwnd;
	PAINTSTRUCT paint = {};
	float scale = 1;
	Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;
};

// 本体の中に置く部品の窓。作った時点では隠れている。押されても、キー入力の相手は変えない。
// 本体を最前面にしている間は、使っているほかのアプリからも、キー入力を奪わない
class Part {
public:
	virtual ~Part();
	Part(const Part &) = delete;
	Part &operator=(const Part &) = delete;

	HWND Window() const { return hwnd; }	// 作れなかったか、本体と一緒に消えた後は空

	std::function<void(const std::wstring &)> onTip;	// 0.5秒乗せたら、そこの説明。離れたら空

protected:
	Part(HWND parent, const Painter &painter);
	void Place(const RECT &area);			// 本体の中での位置。画素。空なら隠す。重なりの順は変えない
	virtual void Draw(Canvas &canvas) = 0;
	virtual LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam);	// 自分で扱わないものは Part::Handle に渡す
	virtual std::wstring TipAt(LPARAM) const { return {}; }	// マウスの下のものの説明。なければ空
	void HideTip();			// 今の説明を消す。そこから離れるまで、また出さない
	void Redraw() const;
	size_t Hit(LPARAM lParam, const std::vector<D2D1_RECT_F> &areas) const;	// マウスの下のものの番号。なければ areas.size()
	// マウスのメッセージを渡す。左ボタンを押した所と離した所が同じボタンなら、離したときにその番号
	std::optional<size_t> Click(UINT message, LPARAM lParam, const std::vector<D2D1_RECT_F> &buttons);

	const Painter &painter;

private:
	static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

	HWND hwnd = nullptr;
	size_t pressed = 0;			// 左ボタンで押しているもの。離したときに使う
	std::wstring tip;			// マウスの下のものの説明
	bool tipShown = false;
};
