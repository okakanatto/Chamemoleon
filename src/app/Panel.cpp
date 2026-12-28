#include "Panel.hpp"

#include <windowsx.h>

#include <algorithm>
#include <string>
#include <utility>

namespace {

constexpr float radius = 5;
constexpr float eyeSize = 18;
constexpr float knobRadius = 7;
constexpr float top = (PanelLayout::height - PanelLayout::row) / 2;
constexpr size_t none = static_cast<size_t>(-1);

const wchar_t *const names[] = { L"速さ", L"文字", L"透明度" };
const Slider sliders[] = { speedSlider, sizeSlider, transparencySlider };

std::wstring Value(size_t dial, int value) {
	return std::to_wstring(value) + (dial == Panel::Speed ? L"字/分" : L"%");
}

}

Panel::Panel(HWND parent, const Painter &source) : Part(parent, source) {
	for (size_t i = 0; i < dialCount; i++) {
		widths.names[i] = painter.Width(names[i]);
		widths.values[i] = painter.Width(Value(i, sliders[i].maximum));
	}
	Arrange();
}

void Panel::SetArea(const RECT &value) {
	if (!EqualRect(&area, &value)) {
		area = value;
		open = false;
		Arrange();
	}
}

void Panel::SetKeys(const std::wstring &toPlay, const std::wstring &toTop) {
	playKey = toPlay;
	topKey = toTop;
}

bool Panel::Set(const State &value) {
	const State before = std::exchange(state, value);
	if (before.hidden != state.hidden || before.pinned != state.pinned || before.playing != state.playing) {
		HideTip();
		Redraw();
	} else if (before.values != state.values) {
		Redraw();
	}
	return before.hidden != state.hidden;
}

void Panel::Roll(Dial dial, int delta) {
	wheel += delta;
	Turn(dial, sliders[dial].Fit(state.values[dial] + wheel / WHEEL_DELTA * sliders[dial].step));
	wheel %= WHEEL_DELTA;
}

bool Panel::Translate(const MSG &message) {
	if (!open) {
		return false;
	}
	if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
		Open(false);
		return true;
	}
	// 「調整」の上なら、押したときの処理が閉じる
	if (IsPress(message.message) && (message.hwnd != Window()
			|| (Unscale(Window(), GET_Y_LPARAM(message.lParam)) < PanelLayout::height && Hit(message.lParam, buttons) != AdjustButton))) {
		Open(false);
	}
	return false;
}

void Panel::Open(bool value) {
	if (open != value) {
		open = value;
		Arrange();
	}
}

void Panel::Arrange() {
	if (!Window()) {
		return;
	}
	const float width = Unscale(Window(), area.right - area.left);
	layout.Arrange(widths, width);
	const auto place = [&](PanelLayout::Item item) {
		return D2D1_RECT_F{ layout.items[item].left, top, layout.items[item].right, top + PanelLayout::row };
	};
	const D2D1_RECT_F eyes = place(PanelLayout::Eyes);
	const float middle = (eyes.left + eyes.right) / 2;
	buttons = { place(PanelLayout::Menu), { eyes.left + 2, eyes.top + 2, middle, eyes.bottom - 2 }, { middle, eyes.top + 2, eyes.right - 2, eyes.bottom - 2 },
		place(PanelLayout::Pin), place(PanelLayout::Play), place(PanelLayout::Top), place(PanelLayout::Adjust) };

	tracks.clear();
	const auto add = [&](size_t dial, const PanelLayout::Area &each, float y) {
		tracks.push_back({ static_cast<Dial>(dial), { each.left, y, each.right, y + PanelLayout::row }, each.trackLeft, each.trackRight });
	};
	for (size_t i = 0; i < dialCount; i++) {
		if (const PanelLayout::Area &each = layout.items[PanelLayout::Speed + i]; each.Shown()) {
			add(i, each, top);
		}
	}
	for (size_t i = 0; open && i < dialCount; i++) {
		add(i, PanelLayout::SheetRow(widths, width), PanelLayout::height + PanelLayout::sheetEdge + PanelLayout::row * static_cast<float>(i));
	}
	const int bottom = Scale(Window(), height + (open ? static_cast<int>(PanelLayout::sheetHeight) : 0));
	Place(IsRectEmpty(&area) ? RECT{} : RECT{ area.left, area.top, area.right, std::min<LONG>(area.top + bottom, area.bottom) });
	Redraw();
}

void Panel::Draw(Canvas &canvas) {
	const float width = canvas.Size().width;
	canvas.tones = state.hidden ? &colors : &shownColors;
	const Colors &tones = *canvas.tones;
	const auto look = [](bool on) { return on ? Look::On : Look::Normal; };
	canvas.Fill({ 0, 0, width, PanelLayout::height }, tones.panel);
	if (state.hidden) {
		canvas.Fill({ 0, PanelLayout::height - 1, width, PanelLayout::height }, tones.line);
	}

	canvas.Button(Icon::Menu, buttons[MenuButton], false, Look::Flat);
	DrawEyes(canvas);
	canvas.Button(Icon::Pin, buttons[PinButton], false, look(state.pinned));
	canvas.Button(state.playing ? Icon::Pause : Icon::Play, buttons[PlayButton], false, look(state.playing));
	canvas.Button(Icon::ToTop, buttons[TopButton], false);
	if (layout.items[PanelLayout::Adjust].Shown()) {
		canvas.Button(Icon::Adjust, buttons[AdjustButton], false, look(open));
	}
	if (open) {
		canvas.Fill({ 0, PanelLayout::height, width, canvas.Size().height }, colors.panel);
		canvas.BottomLine(colors.track);
	}
	for (const Track &track : tracks) {
		DrawTrack(canvas, track);
	}
}

void Panel::DrawEyes(Canvas &canvas) const {
	const Colors &tones = *canvas.tones;
	const D2D1_RECT_F frame = { buttons[HideEye].left - 2, top, buttons[ShowEye].right + 2, top + PanelLayout::row };
	canvas.Fill(frame, tones.button, radius);
	canvas.Frame(frame, state.hidden ? tones.track : tones.line, radius);
	for (const Button eye : { HideEye, ShowEye }) {
		const D2D1_RECT_F &box = buttons[eye];
		const bool now = (eye == HideEye) == state.hidden;
		const uint32_t ground = !now ? tones.button : state.hidden ? colors.hidden : tones.on;
		const uint32_t ink = !now ? tones.subText : state.hidden ? colors.shareIcon : tones.onText;
		if (now) {
			canvas.Fill(box, ground, radius - 2);
		}
		canvas.Draw(eye == HideEye ? Icon::EyeOff : Icon::Eye, { (box.left + box.right - eyeSize) / 2, (box.top + box.bottom - eyeSize) / 2 }, ink, ground);
	}
}

void Panel::DrawTrack(Canvas &canvas, const Track &track) const {
	const Colors &tones = track.area.top < PanelLayout::height ? *canvas.tones : colors;
	const auto bar = [&](float left, float right, float half, uint32_t color) {
		const float middle = (track.area.top + track.area.bottom) / 2;
		canvas.Fill({ left, middle - half, right, middle + half }, color, half);
	};
	const float knob = Knob(track);
	canvas.Text(names[track.dial], track.area, tones.subText);
	bar(track.left, track.right, 2, tones.track);
	bar(track.left, knob, 2, tones.text);
	bar(knob - knobRadius, knob + knobRadius, knobRadius, tones.text);
	bar(knob - knobRadius + 2, knob + knobRadius - 2, knobRadius - 2, tones.button);
	canvas.Text(Value(track.dial, state.values[track.dial]), { track.right + PanelLayout::beside, track.area.top, track.area.right, track.area.bottom }, tones.text);
}

// つまみは、溝の端からはみ出さない。名前や値に重なるため
float Panel::Knob(const Track &track) const {
	return track.left + knobRadius + (track.right - track.left - knobRadius * 2) * static_cast<float>(sliders[track.dial].Place(state.values[track.dial]));
}

size_t Panel::TrackAt(float x, float y) const {
	const auto found = std::find_if(tracks.begin(), tracks.end(), [&](const Track &each) {
		return x >= each.left && x < each.right && y >= each.area.top && y < each.area.bottom;
	});
	return static_cast<size_t>(found - tracks.begin());
}

void Panel::Turn(Dial dial, int value) {
	if (value != state.values[dial] && onTurn) {
		onTurn(dial, value);
	}
}

std::wstring Panel::TipAt(LPARAM lParam) const {
	switch (Hit(lParam, buttons)) {
	case MenuButton:
		return L"メニュー　F10";
	case HideEye:
		return state.hidden ? L"相手から見えていません" : L"相手から見えないようにする";
	case ShowEye:
		return state.hidden ? L"相手から見えるようにする" : L"相手から見えています";
	case PinButton:
		return state.pinned ? L"最前面をオフにする　Ctrl+Shift+P" : L"最前面にする　Ctrl+Shift+P";
	case PlayButton:
		return (state.playing ? L"文字送りを止める　" : L"文字送りを始める　") + playKey;
	case TopButton:
		return L"先頭へ　" + topKey;
	case AdjustButton:
		return L"速さ、文字の大きさ、透明度";
	}
	return {};
}

LRESULT Panel::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	const auto dip = [this](LONG pixels) { return Unscale(Window(), pixels); };
	const auto follow = [&] {
		const Track &track = tracks[held];
		const float along = dip(GET_X_LPARAM(lParam)) - grip - track.left - knobRadius;
		Turn(track.dial, sliders[track.dial].Value(along / (track.right - track.left - knobRadius * 2)));
	};
	switch (message) {
	case WM_DPICHANGED_AFTERPARENT:
		Arrange();
		return 0;
	case WM_LBUTTONDOWN:
		HideTip();
		if (const size_t track = TrackAt(dip(GET_X_LPARAM(lParam)), dip(GET_Y_LPARAM(lParam))); track < tracks.size()) {
			const float away = dip(GET_X_LPARAM(lParam)) - Knob(tracks[track]);
			held = track;
			grip = std::abs(away) <= knobRadius ? away : 0;		// つまみの上なら、押しただけでは動かさない
			SetCapture(Window());
			follow();
			return 0;
		}
		[[fallthrough]];
	case WM_LBUTTONUP:
		if (held < tracks.size()) {
			ReleaseCapture();
		} else if (const auto button = Click(message, lParam, buttons)) {
			if (*button == AdjustButton) {
				Open(!open);
			} else if (*button != (state.hidden ? HideEye : ShowEye) && onPress) {
				onPress(static_cast<Button>(*button));
			}
		}
		return 0;
	case WM_CAPTURECHANGED:
		held = none;
		return 0;
	case WM_MOUSEMOVE:
		if (held < tracks.size()) {
			follow();
			return 0;
		}
		break;
	case WM_MOUSEWHEEL: {
		POINT at = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(Window(), &at);
		if (const size_t track = TrackAt(dip(at.x), dip(at.y)); track < tracks.size()) {
			Roll(tracks[track].dial, GET_WHEEL_DELTA_WPARAM(wParam));
		}
		return 0;
	}
	}
	return Part::Handle(message, wParam, lParam);
}
