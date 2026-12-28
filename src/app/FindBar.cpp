#include "FindBar.hpp"

#include <windowsx.h>
#include <Scintilla.h>
#include <imm.h>

#include <algorithm>
#include <utility>

namespace {

constexpr float radius = 4;
constexpr float textMinimum = 24;		// 件数を出しても、入力欄に残す幅
constexpr float countGap = 6;			// 入力欄と件数の間

// 条件の面
constexpr float panelSide = 10;
constexpr float panelEdge = 8;

struct Choice {
	const wchar_t *name;
	Icon icon;
	bool FindBar::Conditions::*value;
};
constexpr Choice choices[] = {
	{ L"大小区別", Icon::Case, &FindBar::Conditions::matchCase },
	{ L"単語", Icon::Word, &FindBar::Conditions::word },
	{ L"正規表現", Icon::Regex, &FindBar::Conditions::regex },
	{ L"選択範囲", Icon::Scope, &FindBar::Conditions::scope },
};
static_assert(std::size(choices) == FindLayout::choices);

D2D1_RECT_F Rect(const FindLayout::Area &area) {
	return { area.left, area.top, area.right, area.bottom };
}

}

class FindBar::Panel : public Part {
public:
	Panel(HWND parent, const Painter &source, FindBar &owner) : Part(parent, source), bar(owner) {}
	using Part::Redraw;

	// room は、出してよい範囲。画素。その上端に、幅いっぱいに出す
	void Open(const RECT &room) {
		const float width = Unscale(Window(), room.right - room.left);
		std::vector<std::wstring> names;
		for (const Choice &choice : choices) {
			names.push_back(choice.name);
		}
		buttons = painter.Buttons(names, { panelSide, panelEdge, width - panelSide, 0 }, FindLayout::row, FindLayout::gap);
		const int bottom = static_cast<int>(buttons.back().bottom + panelEdge) + 1;
		Place({ room.left, room.top, room.right, std::min<LONG>(room.top + Scale(Window(), bottom), room.bottom) });
	}
	void Close() {
		Place({});
	}

private:
	void Draw(Canvas &canvas) override {
		const D2D1_SIZE_F size = canvas.Size();
		canvas.Fill({ 0, 0, size.width, size.height }, colors.panel);
		canvas.BottomLine(colors.track);
		for (size_t i = 0; i < buttons.size(); i++) {
			bar.DrawButton(canvas, static_cast<Control>(MatchCase + i), buttons[i], true);
		}
	}
	LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) override {
		if (const auto button = Click(message, lParam, buttons)) {
			bar.Press(static_cast<Control>(MatchCase + *button));
			return 0;
		}
		return Part::Handle(message, wParam, lParam);
	}

	FindBar &bar;
	std::vector<D2D1_RECT_F> buttons;
};

FindBar::FindBar(HWND parent, const Painter &source) : Part(parent, source), areas(controlCount),
	search(Window()), replacement(Window()), panel(std::make_unique<Panel>(parent, source, *this)) {
	if (!search.Window() || !replacement.Window() || !panel->Window()) {
		DestroyWindow(Window());
		return;
	}
	// 日本語入力がオンでも、ボタンの上のスペースとEnterが、そのまま届くようにする
	ImmAssociateContext(Window(), nullptr);
	search.onChange = [this] {
		recalled = history.size();
		if (onChange) {
			onChange();
		}
	};
	replacement.onChange = [this] {
		if (onReplacementChange) {
			onReplacementChange();
		}
	};
	for (const Control control : { SearchField, ReplacementField }) {
		Input &input = *Field(control);
		input.onFocus = [this, control] {
			if (Field(control)->Focused()) {
				focused = control;
			}
			Redraw();
		};
		input.onKey = [this, control](WPARAM key, LPARAM) { return Key(control, key, GetKeyState(VK_SHIFT) < 0); };
	}
}

FindBar::~FindBar() {
	if (Window()) {
		DestroyWindow(Window());	// 入力欄が先になくなると、消えていく間の知らせを受けられない
	}
}

void FindBar::Open(bool replace) {
	ShowPanel(false);
	open = true;
	replacing = replace;
	Arrange();
}

void FindBar::Close() {
	if (!open) {
		return;
	}
	Settle();
	Remember();
	open = false;
	Arrange();
}

int FindBar::Height() const {
	return !open ? 0 : replacing ? tall : height;
}

void FindBar::SetArea(const RECT &value) {
	if (EqualRect(&area, &value)) {
		return;
	}
	ShowPanel(false);
	area = value;
	Arrange();
}

void FindBar::Arrange() {
	if (!Window()) {
		return;
	}
	if (!open || IsRectEmpty(&area)) {
		ShowPanel(false);
		HideTip();
		if (Focused()) {
			SetFocus(GetParent(Window()));	// 隠す前に、キー入力を本体へ返す
		}
		Place({});
		return;
	}
	layout.Arrange(Unscale(Window(), area.right - area.left));

	areas.assign(controlCount, {});
	areas[SearchField] = Rect(layout.search);
	areas[PreviousButton] = Rect(layout.previous);
	areas[NextButton] = Rect(layout.next);
	for (size_t i = 0; i < layout.conditions.size(); i++) {
		areas[(layout.wide ? MatchCase : MenuButton) + i] = Rect(layout.conditions[i]);
	}
	areas[CloseButton] = Rect(layout.close);
	if (replacing) {
		areas[ReplacementField] = Rect(layout.replacement);
		areas[ReplaceButton] = Rect(layout.replace);
		areas[ReplaceAllButton] = Rect(layout.replaceAll);
	}

	if (!Shown(focused)) {
		// 置き直して、なくなった。代わりのものへ移る
		const Control instead = focused <= ReplaceAllButton ? SearchField : layout.wide ? MatchCase : MenuButton;
		if (Focused()) {
			MoveTo(instead);
		}
		focused = instead;
	}

	Place({ area.left, area.top, area.right, std::min<LONG>(area.top + Scale(Window(), Height()), area.bottom) });
	PlaceSearch();
	const D2D1_RECT_F &field = areas[ReplacementField];
	replacement.Place(Pixels(Window(), { field.left + FindLayout::padding, field.top + 1, field.right - FindLayout::padding, field.bottom - 1 }));
	Redraw();
}

void FindBar::PlaceSearch() {
	const D2D1_RECT_F &field = areas[SearchField];
	const float left = field.left + FindLayout::padding;
	float right = field.right - FindLayout::padding;
	countArea = {};
	if (const float width = painter.Width(count); width > 0 && right - width - countGap - left >= textMinimum) {
		countArea = { right - width, field.top, right, field.bottom };
		right = countArea.left - countGap;
	}
	search.Place(Pixels(Window(), { left, field.top + 1, right, field.bottom - 1 }));
}

void FindBar::ShowPanel(bool value) {
	if (panelOpen == value) {
		return;
	}
	panelOpen = value;
	if (panelOpen) {
		panel->Open({ area.left, area.top + Scale(Window(), Height()), area.right, area.bottom });
	} else {
		panel->Close();
		if (!Shown(focused)) {
			focused = MenuButton;
		}
	}
	held = 0;
	Redraw();
}

void FindBar::Focus() {
	MoveTo(SearchField);
}

bool FindBar::Focused() const {
	return Window() && (GetFocus() == Window() || search.Focused() || replacement.Focused());
}

bool FindBar::Translate(const MSG &message) {
	if (!panelOpen) {
		return false;
	}
	if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
		ShowPanel(false);
		return true;
	}
	// 面を出したボタンの上なら、押したときの処理が閉じる
	if (IsPress(message.message) && message.hwnd != panel->Window() && (message.hwnd != Window() || Hit(message.lParam) != MenuButton)) {
		ShowPanel(false);
	}
	return false;
}

void FindBar::SetSearch(std::string_view text) {
	search.SetText(text);
	recalled = history.size();
}

void FindBar::Check(const Conditions &value) {
	conditions = value;
	Redraw();
	panel->Redraw();
}

void FindBar::SetCount(std::wstring text, bool newCaution) {
	if (count == text && caution == newCaution) {
		return;
	}
	count = std::move(text);
	caution = newCaution;
	PlaceSearch();
	Redraw();
}

void FindBar::Remember() {
	std::string text = search.Text();
	if (text.empty()) {
		return;
	}
	std::erase(history, text);
	history.push_back(std::move(text));
	recalled = history.size();
}

void FindBar::Recall(bool older) {
	const std::string now = search.Text();
	if (recalled == history.size()) {
		draft = now;
	}
	// 今と同じものは飛ばす。押しても変わらないように見えるため
	for (size_t i = recalled; older ? i > 0 : i < history.size();) {
		i = older ? i - 1 : i + 1;
		const std::string &text = i == history.size() ? draft : history[i];
		if (text != now) {
			recalled = i;
			search.SetText(text);
			if (onChange) {
				onChange();
			}
			return;
		}
	}
}

std::wstring FindBar::TipAt(LPARAM lParam) const {
	switch (const Control control = Hit(lParam)) {
	case PreviousButton:
		return L"前を検索　Shift+F3";
	case NextButton:
		return L"次を検索　F3";
	case ReplaceButton:
		return L"置換";
	case ReplaceAllButton:
		return L"すべて置換";
	case MenuButton:
		return L"大小区別、単語、正規表現、選択範囲";
	case MatchCase:
	case Word:
	case Regex:
	case Scope:
		return choices[control - MatchCase].name;
	case CloseButton:
		return L"閉じる　Esc";
	default:
		return {};
	}
}

bool FindBar::Shown(Control control) const {
	return areas[control].right > 0 || (panelOpen && control >= MatchCase && control <= Scope);
}

Input *FindBar::Field(Control control) {
	return control == SearchField ? &search : control == ReplacementField ? &replacement : nullptr;
}

void FindBar::Draw(Canvas &canvas) {
	const D2D1_SIZE_F size = canvas.Size();
	canvas.Fill({ 0, 0, size.width, size.height }, colors.panel);
	canvas.BottomLine(colors.line);
	for (size_t i = 0; i < areas.size(); i++) {
		const auto control = static_cast<Control>(i);
		if (areas[i].right <= 0) {
			continue;
		}
		if (const Input *const field = Field(control)) {
			canvas.Fill(areas[i], colors.body, radius);
			canvas.Frame(areas[i], field->Focused() ? colors.text : colors.track, radius);
		} else {
			DrawButton(canvas, control, areas[i]);
		}
	}
	canvas.Text(count, countArea, caution ? colors.caution : colors.subText, DWRITE_TEXT_ALIGNMENT_TRAILING);
}

void FindBar::DrawButton(Canvas &canvas, Control control, const D2D1_RECT_F &button, bool named) const {
	const bool ring = focused == control && GetFocus() == Window();
	const auto look = [](bool on) { return on ? Look::On : Look::Normal; };
	switch (control) {
	case PreviousButton:
		canvas.Button(Icon::Up, button, ring);
		break;
	case NextButton:
		canvas.Button(Icon::Down, button, ring);
		break;
	case CloseButton:
		canvas.Button(Icon::Close, button, ring, Look::Flat);
		break;
	case MenuButton:
		canvas.Button(Icon::Adjust, button, ring, look(conditions != Conditions()));
		break;
	case ReplaceButton:
		canvas.Button(Icon::Replace, button, ring);
		break;
	case ReplaceAllButton:
		canvas.Button(L"All", button, ring);
		break;
	default: {
		const Choice &choice = choices[control - MatchCase];
		const Look now = look(conditions.*choice.value);
		named ? canvas.Button(choice.name, button, ring, now) : canvas.Button(choice.icon, button, ring, now);
		break;
	}
	}
}

FindBar::Control FindBar::Hit(LPARAM lParam) const {
	return static_cast<Control>(Part::Hit(lParam, areas));
}

void FindBar::MoveTo(Control control) {
	focused = control;
	held = 0;
	if (Input *const field = Field(control)) {
		SetFocus(field->Window());
		field->SelectAll();
	} else {
		SetFocus(Window());
	}
	Redraw();
	panel->Redraw();
}

bool FindBar::Key(Control control, WPARAM key, bool shift) {
	switch (key) {
	case VK_TAB: {
		size_t to = control;
		do {
			to = (to + (shift ? controlCount - 1 : 1)) % controlCount;
		} while (!Shown(static_cast<Control>(to)));
		MoveTo(static_cast<Control>(to));
		return true;
	}
	case VK_ESCAPE:
		if (panelOpen) {
			ShowPanel(false);
		} else {
			Act(Action::Close);
		}
		return true;
	case VK_RETURN:
		if (!Field(control)) {
			return false;
		}
		Act(control == ReplacementField ? Action::Replace : shift ? Action::Previous : Action::Next);
		return true;
	case VK_UP:
	case VK_DOWN:
		if (control != SearchField) {
			return false;
		}
		Recall(key == VK_UP);
		return true;
	}
	return false;
}

void FindBar::Settle() {
	search.Settle();
	replacement.Settle();
}

void FindBar::Press(Control control) {
	Settle();
	// 本文にいるままだと、移って選んだ一致が、続けて押したEnterで消える。ほかのソフトを使っている間は、キー入力を奪わない
	if (control != CloseButton && !Focused() && GetActiveWindow() == GetParent(Window())) {
		Focus();
	}
	switch (control) {
	case PreviousButton:
		Act(Action::Previous);
		break;
	case NextButton:
		Act(Action::Next);
		break;
	case CloseButton:
		Act(Action::Close);
		break;
	case ReplaceButton:
		Act(Action::Replace);
		break;
	case ReplaceAllButton:
		Act(Action::ReplaceAll);
		break;
	case MenuButton:
		ShowPanel(!panelOpen);
		break;
	default: {
		bool &value = conditions.*choices[control - MatchCase].value;
		value = !value;
		Redraw();
		panel->Redraw();
		if (onChange) {
			onChange();
		}
		break;
	}
	}
}

void FindBar::Act(Action action) {
	if (action != Action::Close) {
		Remember();
	}
	if (onAction) {
		onAction(action);
	}
}

LRESULT FindBar::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_DPICHANGED_AFTERPARENT:
		ShowPanel(false);
		Arrange();
		return 0;
	case WM_NOTIFY: {
		const auto &notification = *reinterpret_cast<const SCNotification *>(lParam);
		for (Input *const each : { &search, &replacement }) {
			if (each->Window() == notification.nmhdr.hwndFrom) {
				each->Notify(notification);
			}
		}
		return 0;
	}
	case WM_SETFOCUS:
	case WM_KILLFOCUS:
		held = 0;
		Redraw();
		panel->Redraw();
		return 0;
	case WM_KEYDOWN:
		if (GetKeyState(VK_CONTROL) < 0) {
			break;
		}
		if (Key(focused, wParam, GetKeyState(VK_SHIFT) < 0)) {
			return 0;
		}
		// 離したときに押したことにする。閉じて本文へ移った後に、続きの改行や空白が入らないように
		if ((wParam == VK_RETURN || wParam == VK_SPACE) && !(lParam & (1 << 30))) {
			held = wParam;
		}
		return 0;
	case WM_KEYUP:
		if (held != 0 && wParam == held) {
			held = 0;
			Press(focused);
			return 0;
		}
		break;
	case WM_LBUTTONDOWN:
		HideTip();
		if (const Input *const field = Field(Hit(lParam))) {
			// 枠と文字の間や、件数の上。入力欄の中を押したのと同じにする
			POINT point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			MapWindowPoints(Window(), field->Window(), &point, 1);
			SendMessageW(field->Window(), message, wParam, MAKELPARAM(point.x, 0));
			return 0;
		}
		Click(message, lParam, areas);
		return 0;
	case WM_LBUTTONUP:
		if (const auto button = Click(message, lParam, areas)) {
			Press(static_cast<Control>(*button));
		}
		return 0;
	case WM_SETCURSOR: {
		POINT point = {};
		GetCursorPos(&point);
		ScreenToClient(Window(), &point);
		if (reinterpret_cast<HWND>(wParam) == Window() && LOWORD(lParam) == HTCLIENT && Field(Hit(MAKELPARAM(point.x, point.y)))) {
			SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
			return TRUE;
		}
		break;
	}
	}
	return Part::Handle(message, wParam, lParam);
}
