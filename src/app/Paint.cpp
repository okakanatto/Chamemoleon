#include "Paint.hpp"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t className[] = L"Chamemoleon.Part";
constexpr float fontSize = 12;
constexpr float unlimited = 100000;		// 折り返さないときの幅
constexpr float buttonPadding = 8;		// 枠と文字の間
constexpr float buttonRadius = 4;
constexpr DWORD hoverTime = 500;
constexpr float menuNameWidth = 400;

UINT32 Length(std::wstring_view text) {
	return static_cast<UINT32>(text.size());
}

bool IsHighSurrogate(wchar_t c) {
	return c >= 0xD800 && c < 0xDC00;
}

bool IsLowSurrogate(wchar_t c) {
	return c >= 0xDC00 && c < 0xE000;
}

D2D1_RECT_F Inset(const D2D1_RECT_F &area, float length) {
	return { area.left + length, area.top + length, area.right - length, area.bottom - length };
}

}

bool UseColors(std::optional<bool> wanted) {
	DWORD light = 1;
	DWORD size = sizeof light;
	RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
	const bool before = std::exchange(dark, wanted.value_or(!light));
	colors = dark ? darkColors : Colors();
	return before != dark;
}

Front::Front(HWND window) : own(window), before(GetForegroundWindow()) {
	if (before != own && SetForegroundWindow(own)) {
		focus = GetFocus();
	}
}

Front::~Front() {
	if (focus && (GetFocus() == focus || !IsWindow(focus)) && GetForegroundWindow() == own && Topmost(own)) {
		SetForegroundWindow(before);
	}
}

Painter::Painter() {
	if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()))
		|| FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(writer.GetAddressOf())))) {
		return;
	}
	factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &round);
	ComPtr<ID2D1GeometrySink> sink;
	if (SUCCEEDED(factory->CreatePathGeometry(&eye)) && SUCCEEDED(eye->Open(&sink))) {
		sink->BeginFigure({ 1.2f, 8 }, D2D1_FIGURE_BEGIN_HOLLOW);
		sink->AddBezier({ { 1.2f, 8 }, { 3.6f, 3.5f }, { 8, 3.5f } });
		sink->AddBezier({ { 12.4f, 3.5f }, { 14.8f, 8 }, { 14.8f, 8 } });
		sink->AddBezier({ { 14.8f, 8 }, { 12.4f, 12.5f }, { 8, 12.5f } });
		sink->AddBezier({ { 3.6f, 12.5f }, { 1.2f, 8 }, { 1.2f, 8 } });
		sink->EndFigure(D2D1_FIGURE_END_CLOSED);
		sink->Close();
	}
	if (SUCCEEDED(factory->CreatePathGeometry(&triangle)) && SUCCEEDED(triangle->Open(sink.ReleaseAndGetAddressOf()))) {
		sink->BeginFigure({ 5, 3.5f }, D2D1_FIGURE_BEGIN_FILLED);
		sink->AddLine({ 5, 12.5f });
		sink->AddLine({ 12, 8 });
		sink->EndFigure(D2D1_FIGURE_END_CLOSED);
		sink->Close();
	}
	if (SUCCEEDED(writer->CreateTextFormat(L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
			DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSize, L"ja-JP", &font))) {
		font->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
		font->SetIncrementalTabStop(132);		// 「キー操作の一覧」の、キーの列の幅
		font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
	}
	CreateTarget();
}

bool Painter::Ready() const {
	return round && eye && triangle && font && target;
}

bool Painter::CreateTarget() const {
	// 描くのは細い帯だけなので、CPUで描く。GPUを使うと、起動が遅くなり、メモリーも増える
	const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
		D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
	return factory && SUCCEEDED(factory->CreateDCRenderTarget(&properties, target.ReleaseAndGetAddressOf()));
}

ComPtr<IDWriteTextLayout> Painter::Layout(std::wstring_view text, float width) const {
	ComPtr<IDWriteTextLayout> layout;
	if (font && SUCCEEDED(writer->CreateTextLayout(text.data(), Length(text), font.Get(), std::max(width, 0.f), unlimited, &layout))) {
		layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
		layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
		// 長いパスのように切れ目のないものも、途中で折り返す
		layout->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
	}
	return layout;
}

float Painter::Width(std::wstring_view text) const {
	DWRITE_TEXT_METRICS metrics = {};
	if (const auto layout = Layout(text, unlimited)) {
		layout->GetMetrics(&metrics);
	}
	return std::ceil(metrics.widthIncludingTrailingWhitespace);
}

float Painter::Height(std::wstring_view text, float width) const {
	DWRITE_TEXT_METRICS metrics = {};
	if (const auto layout = Layout(text, width)) {
		layout->GetMetrics(&metrics);
	}
	return std::ceil(metrics.height);
}

std::wstring Painter::MenuName(std::wstring_view name) const {
	std::wstring shown = Shorten(name, menuNameWidth);
	// メニューでは、& が次の文字の下線になる
	for (size_t at = shown.find(L'&'); at != shown.npos; at = shown.find(L'&', at + 2)) {
		shown.insert(at, 1, L'&');
	}
	return shown;
}

std::wstring Painter::Shorten(std::wstring_view name, float width) const {
	if (Width(name) <= width) {
		return std::wstring(name);
	}
	size_t extension = 0;
	if (const size_t dot = name.rfind(L'.'); dot != name.npos && name.size() - dot <= 8) {
		extension = name.size() - dot;
	}
	// 拡張子のほかに count 文字を残す。奇数なら、後ろを1文字多くする
	const auto keep = [&](size_t count) {
		size_t head = count / 2;
		size_t tail = name.size() - extension - (count - head);
		// 2つで1文字のものを、途中で切らない
		if (head > 0 && IsHighSurrogate(name[head - 1])) {
			head--;
		}
		if (tail < name.size() && IsLowSurrogate(name[tail])) {
			tail++;
		}
		return std::wstring(name.substr(0, head)) + L'…' + std::wstring(name.substr(tail));
	};
	// 収まる中で、いちばん多く残す
	size_t fits = 0;
	size_t over = name.size() - extension;
	while (over - fits > 1) {
		const size_t middle = (fits + over) / 2;
		(Width(keep(middle)) <= width ? fits : over) = middle;
	}
	return keep(fits);
}

std::vector<D2D1_RECT_F> Painter::Buttons(const std::vector<std::wstring> &texts, const D2D1_RECT_F &area, float height, float gap) const {
	std::vector<D2D1_RECT_F> buttons;
	float left = area.left;
	float top = area.top;
	for (const std::wstring &text : texts) {
		const float width = Width(text) + buttonPadding * 2;
		if (left > area.left && left + width > area.right) {
			left = area.left;
			top += height + gap;
		}
		buttons.push_back({ left, top, left + width, top + height });
		left += width + gap;
	}
	return buttons;
}

Canvas::Canvas(const Painter &source, HWND window) : painter(source), hwnd(window) {
	const HDC dc = BeginPaint(hwnd, &paint);
	RECT client = {};
	GetClientRect(hwnd, &client);
	const float dpi = static_cast<float>(GetDpiForWindow(hwnd));
	scale = dpi / 96;
	for (int i = 0; i < 2 && !brush; i++) {
		if (!painter.target && !painter.CreateTarget()) {
			break;
		}
		if (FAILED(painter.target->BindDC(dc, &client))
			|| FAILED(painter.target->CreateSolidColorBrush(D2D1::ColorF(0), &brush))) {
			painter.target.Reset();		// 使えなくなっていた。1回だけ作り直す
		}
	}
	if (brush) {
		painter.target->SetDpi(dpi, dpi);
		painter.target->BeginDraw();
	}
}

Canvas::~Canvas() {
	const bool lost = brush && painter.target->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET);
	brush.Reset();
	EndPaint(hwnd, &paint);
	if (lost) {
		// いま描いたものは出ていない。作り直してから、もう一度描く
		painter.target.Reset();
		InvalidateRect(hwnd, nullptr, FALSE);
	}
}

D2D1_SIZE_F Canvas::Size() const {
	RECT client = {};
	GetClientRect(hwnd, &client);
	return { static_cast<float>(client.right) / scale, static_cast<float>(client.bottom) / scale };
}

float Canvas::Snap(float length) const {
	return std::round(length * scale) / scale;
}

float Canvas::Thickness(float length) const {
	return std::max(1.f, std::floor(length * scale)) / scale;
}

void Canvas::Use(uint32_t color) {
	brush->SetColor(D2D1::ColorF(color));
}

void Canvas::Zoom(float factor) {
	painter.target->SetTransform(D2D1::Matrix3x2F::Scale(factor, factor));
}

void Canvas::Fill(const D2D1_RECT_F &area, uint32_t color, float radius) {
	Use(color);
	const D2D1_RECT_F snapped = { Snap(area.left), Snap(area.top), Snap(area.right), Snap(area.bottom) };
	if (radius > 0) {
		painter.target->FillRoundedRectangle({ snapped, radius, radius }, brush.Get());
	} else {
		painter.target->FillRectangle(snapped, brush.Get());
	}
}

void Canvas::Frame(const D2D1_RECT_F &area, uint32_t color, float radius, float thickness) {
	Use(color);
	const float line = Thickness(thickness);
	// 線は、渡した図形の両側に半分ずつ描かれる
	const D2D1_RECT_F center = Inset({ Snap(area.left), Snap(area.top), Snap(area.right), Snap(area.bottom) }, line / 2);
	const float corner = std::max(0.f, radius - line / 2);
	painter.target->DrawRoundedRectangle({ center, corner, corner }, brush.Get(), line);
}

void Canvas::TopLine(uint32_t color) {
	Fill({ 0, 0, Size().width, Thickness(1) }, color);
}

void Canvas::BottomLine(uint32_t color) {
	const D2D1_SIZE_F size = Size();
	Fill({ 0, size.height - Thickness(1), size.width, size.height }, color);
}

void Canvas::Text(std::wstring_view text, const D2D1_RECT_F &area, uint32_t color, DWRITE_TEXT_ALIGNMENT align) {
	Use(color);
	painter.font->SetTextAlignment(align);
	painter.target->DrawText(text.data(), Length(text), painter.font.Get(), area, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Canvas::Paragraph(std::wstring_view text, const D2D1_RECT_F &area, uint32_t color) {
	const auto layout = painter.Layout(text, area.right - area.left);
	if (!layout) {
		return;
	}
	Use(color);
	painter.target->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
	painter.target->DrawTextLayout({ area.left, area.top }, layout.Get(), brush.Get());
	painter.target->PopAxisAlignedClip();
}

void Canvas::Draw(Icon icon, D2D1_POINT_2F leftTop, uint32_t color, uint32_t ground) {
	ID2D1DCRenderTarget &target = *painter.target.Get();
	const float size = icon == Icon::Eye || icon == Icon::EyeOff ? 18.f / 16 : 1;
	target.SetTransform(D2D1::Matrix3x2F::Scale(size, size) * D2D1::Matrix3x2F::Translation(Snap(leftTop.x), Snap(leftTop.y)));
	Use(color);
	const auto line = [&](std::initializer_list<D2D1_POINT_2F> points, float thickness = 1.5f) {
		for (const D2D1_POINT_2F *at = points.begin(); at + 1 < points.end(); at++) {
			target.DrawLine(at[0], at[1], brush.Get(), thickness, painter.round.Get());
		}
	};
	const auto circle = [&](float x, float y, float radius) {
		target.DrawEllipse({ { x, y }, radius, radius }, brush.Get(), 1.5f);
	};
	switch (icon) {
	case Icon::Close:
		line({ { 4, 4 }, { 12, 12 } });
		line({ { 12, 4 }, { 4, 12 } });
		break;
	case Icon::Down:
		line({ { 4, 6 }, { 8, 10 }, { 12, 6 } });
		break;
	case Icon::Up:
		line({ { 4, 10 }, { 8, 6 }, { 12, 10 } });
		break;
	case Icon::Eye:
	case Icon::EyeOff:
		target.DrawGeometry(painter.eye.Get(), brush.Get(), 1.5f, painter.round.Get());
		circle(8, 8, 2);
		if (icon == Icon::EyeOff) {
			Use(ground);
			line({ { 3.7f, 14.5f }, { 13.9f, 3.1f } });
			Use(color);
			line({ { 2.6f, 13.4f }, { 12.8f, 2 } });
		}
		break;
	case Icon::Menu:
		for (const float y : { 4.5f, 8.f, 11.5f }) {
			line({ { 2.5f, y }, { 13.5f, y } });
		}
		break;
	case Icon::Pin:
		line({ { 5.5f, 2.5f }, { 10.5f, 2.5f } });
		line({ { 6.5f, 2.5f }, { 6.5f, 6.5f }, { 4, 9.5f }, { 12, 9.5f }, { 9.5f, 6.5f }, { 9.5f, 2.5f } });
		line({ { 8, 9.5f }, { 8, 14 } });
		break;
	case Icon::Play:
		target.FillGeometry(painter.triangle.Get(), brush.Get());
		target.DrawGeometry(painter.triangle.Get(), brush.Get(), 1.5f, painter.round.Get());
		break;
	case Icon::Pause:
		line({ { 5.5f, 4 }, { 5.5f, 12 } }, 2.4f);
		line({ { 10.5f, 4 }, { 10.5f, 12 } }, 2.4f);
		break;
	case Icon::ToTop:
		line({ { 3.5f, 3 }, { 12.5f, 3 } });
		line({ { 8, 13 }, { 8, 6 } });
		line({ { 5, 8.5f }, { 8, 5.5f }, { 11, 8.5f } });
		break;
	case Icon::Adjust:
		line({ { 2, 5 }, { 7.5f, 5 } });
		line({ { 11, 5 }, { 14, 5 } });
		line({ { 2, 11 }, { 5, 11 } });
		line({ { 8.5f, 11 }, { 14, 11 } });
		circle(9.2f, 5, 1.7f);
		circle(6.7f, 11, 1.7f);
		break;
	case Icon::Case:		// Aa
		line({ { 1, 12.5f }, { 4.5f, 3.5f }, { 8, 12.5f } });
		line({ { 2.3f, 9.5f }, { 6.7f, 9.5f } });
		circle(11.8f, 9.8f, 2.5f);
		line({ { 14.4f, 7 }, { 14.4f, 12.5f } });
		break;
	case Icon::Word:		// 下を囲んだ ab
		circle(4, 7, 2);
		line({ { 6.2f, 4.8f }, { 6.2f, 9 } });
		line({ { 9.6f, 2.5f }, { 9.6f, 9 } });
		circle(11.8f, 7, 2);
		line({ { 1, 11 }, { 1, 13.5f }, { 15, 13.5f }, { 15, 11 } });
		break;
	case Icon::Regex:		// .*
		target.FillRectangle({ 2, 10.5f, 5, 13.5f }, brush.Get());
		line({ { 10, 2.5f }, { 10, 10.5f } });
		line({ { 6.5f, 4.5f }, { 13.5f, 8.5f } });
		line({ { 6.5f, 8.5f }, { 13.5f, 4.5f } });
		break;
	case Icon::Scope:		// 四隅で囲んだ行
		line({ { 2, 5 }, { 2, 2 }, { 5, 2 } });
		line({ { 11, 2 }, { 14, 2 }, { 14, 5 } });
		line({ { 14, 11 }, { 14, 14 }, { 11, 14 } });
		line({ { 5, 14 }, { 2, 14 }, { 2, 11 } });
		line({ { 5, 6.5f }, { 11, 6.5f } });
		line({ { 5, 9.5f }, { 9, 9.5f } });
		break;
	case Icon::Replace:		// 向かい合う矢印
		line({ { 2.5f, 5.5f }, { 13, 5.5f } });
		line({ { 10.5f, 3 }, { 13, 5.5f }, { 10.5f, 8 } });
		line({ { 13.5f, 10.5f }, { 3, 10.5f } });
		line({ { 5.5f, 8 }, { 3, 10.5f }, { 5.5f, 13 } });
		break;
	}
	target.SetTransform(D2D1::Matrix3x2F::Identity());
}

void Canvas::Button(std::wstring_view text, const D2D1_RECT_F &area, bool focused, Look look) {
	Plate(area, focused, look);
	Text(text, area, look == Look::On ? tones->onText : tones->text, DWRITE_TEXT_ALIGNMENT_CENTER);
}

void Canvas::Button(Icon icon, const D2D1_RECT_F &area, bool focused, Look look) {
	Plate(area, focused, look);
	Draw(icon, { (area.left + area.right) / 2 - 8, (area.top + area.bottom) / 2 - 8 }, look == Look::On ? tones->onText : tones->text);
}

void Canvas::Plate(const D2D1_RECT_F &area, bool focused, Look look) {
	if (look == Look::On) {
		Fill(area, tones->on, buttonRadius);
	} else if (look == Look::Normal) {
		Fill(area, tones->button, buttonRadius);
		Frame(area, tones->line, buttonRadius);
	}
	if (focused) {
		Frame(Inset(area, -3), colors.text, buttonRadius + 3, 2);
	}
}

Part::Part(HWND parent, const Painter &source) : painter(source) {
	const HINSTANCE instance = GetModuleHandleW(nullptr);
	WNDCLASSW windowClass = {};
	windowClass.lpfnWndProc = Procedure;
	windowClass.hInstance = instance;
	windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	windowClass.lpszClassName = className;
	RegisterClassW(&windowClass);		// 2つ目からは、もうあるので失敗する
	hwnd = CreateWindowExW(0, className, nullptr, WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
		0, 0, 0, 0, parent, nullptr, instance, nullptr);
	if (hwnd) {
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	}
}

Part::~Part() {
	if (hwnd) {
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);		// 派生クラスはもうないので、知らせを受け取らない
		DestroyWindow(hwnd);
	}
}

LRESULT CALLBACK Part::Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	const auto part = reinterpret_cast<Part *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (!part) {
		return DefWindowProcW(window, message, wParam, lParam);
	}
	if (message == WM_NCDESTROY) {
		part->hwnd = nullptr;
		SetWindowLongPtrW(window, GWLP_USERDATA, 0);
		return DefWindowProcW(window, message, wParam, lParam);
	}
	return part->Handle(message, wParam, lParam);
}

LRESULT Part::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_PAINT: {
		Canvas canvas(painter, hwnd);
		if (canvas.Ready()) {
			Draw(canvas);
		}
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;		// 全部を一度に描く。先に消すと、ちらつく
	case WM_SIZE:
	case WM_DPICHANGED_AFTERPARENT:
		Redraw();
		return 0;
	case WM_CONTEXTMENU:
		return 0;		// 渡すと、本体が本文のメニューを出す
	case WM_MOUSEACTIVATE:
		if (Topmost(GetAncestor(hwnd, GA_ROOT))) {
			return MA_NOACTIVATE;
		}
		break;
	case WM_MOUSEMOVE:
		if (std::wstring under = TipAt(lParam); under != tip) {
			HideTip();
			tip = std::move(under);
			TRACKMOUSEEVENT track = { sizeof track, TME_HOVER | TME_LEAVE, hwnd, hoverTime };
			TrackMouseEvent(&track);
		}
		return 0;
	case WM_MOUSEHOVER:
		if (!tip.empty() && onTip) {
			tipShown = true;
			onTip(tip);
		}
		return 0;
	case WM_MOUSELEAVE:
		HideTip();
		tip.clear();
		return 0;
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

void Part::Place(const RECT &area) {
	if (IsRectEmpty(&area)) {
		ShowWindow(hwnd, SW_HIDE);
	} else {
		SetWindowPos(hwnd, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
			SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	}
}

void Part::Redraw() const {
	if (hwnd) {		// 空のまま渡すと、画面全体が描き直しになる
		InvalidateRect(hwnd, nullptr, FALSE);
	}
}

void Part::HideTip() {
	TRACKMOUSEEVENT track = { sizeof track, TME_CANCEL | TME_HOVER, hwnd, 0 };
	TrackMouseEvent(&track);
	if (std::exchange(tipShown, false) && onTip) {
		onTip({});
	}
}

size_t Part::Hit(LPARAM lParam, const std::vector<D2D1_RECT_F> &areas) const {
	const float x = Unscale(hwnd, GET_X_LPARAM(lParam));
	const float y = Unscale(hwnd, GET_Y_LPARAM(lParam));
	const auto found = std::find_if(areas.begin(), areas.end(), [&](const D2D1_RECT_F &each) {
		return x >= each.left && x < each.right && y >= each.top && y < each.bottom;
	});
	return static_cast<size_t>(found - areas.begin());
}

std::optional<size_t> Part::Click(UINT message, LPARAM lParam, const std::vector<D2D1_RECT_F> &buttons) {
	const size_t hit = Hit(lParam, buttons);
	if (message == WM_LBUTTONDOWN && hit < buttons.size()) {
		pressed = hit;
		SetCapture(hwnd);
	} else if (message == WM_LBUTTONUP && GetCapture() == hwnd) {
		ReleaseCapture();
		if (hit == pressed && hit < buttons.size()) {
			return hit;
		}
	}
	return std::nullopt;
}
