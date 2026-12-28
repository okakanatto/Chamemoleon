#include "Document.hpp"

#include "Cp932.hpp"
#include "Paint.hpp"

#include <Scintilla.h>

#include <algorithm>
#include <cmath>
#include <new>
#include <string_view>
#include <utility>

namespace {

constexpr int tabWidth = 4;
constexpr char wideSpace[] = "\xE3\x80\x80";	// 全角の空白
constexpr int headingStyle = 1;		// 見出しの、Scintillaの書式の番号

// 幅や文字サイズを変えたとき、折り返しの計算を待つ長さ。超えたら、後から少しずつ進める。バイト
constexpr LRESULT longText = 1024 * 1024;

int EolMode(codec::Eol eol) {
	return eol == codec::Eol::CrLf ? SC_EOL_CRLF : eol == codec::Eol::Lf ? SC_EOL_LF : SC_EOL_CR;
}

// 「# 」で始まる。# は6つまで
bool StartsHeading(std::string_view text) {
	const std::string_view rest = text.substr(std::min(text.find_first_not_of('#'), text.size()));
	const size_t marks = text.size() - rest.size();
	return marks >= 1 && marks <= 6 && (rest.starts_with(' ') || rest.starts_with('\t') || rest.starts_with(wideSpace));
}


}

Document::Document(HWND parent) {
	hwnd = CreateWindowExW(0, L"Scintilla", nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, nullptr, nullptr, nullptr);
	if (!hwnd) {
		return;
	}
	RevokeDragDrop(hwnd);	// Scintillaの受け手は、ファイルを拒む。外せば、本体が受け取る
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Procedure)));

	SetUpEditor(hwnd);
	Send(SCI_SETMODEVENTMASK, SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT | SC_MOD_CONTAINER);
	Send(SCI_SETWRAPMODE, SC_WRAP_CHAR);
	Send(SCI_SETWRAPINDENTMODE, SC_WRAPINDENT_SAME);
	Send(SCI_SETADDITIONALSELECTIONTYPING, TRUE);
	Send(SCI_SETSCROLLWIDTH, 1);
	Send(SCI_SETSCROLLWIDTHTRACKING, TRUE);
	Send(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);	// 見えている行の計算を残す。既定では、カーソルのない長い行を、描くたびに計算し直す
	for (const int indicator : { matchIndicator, currentIndicator }) {
		Send(SCI_INDICSETSTYLE, indicator, INDIC_FULLBOX);
		Send(SCI_INDICSETALPHA, indicator, 255);
		Send(SCI_INDICSETOUTLINEALPHA, indicator, 255);
		Send(SCI_INDICSETUNDER, indicator, TRUE);
	}
	Reset();

	Send(SCI_SETMARGINTYPEN, 0, SC_MARGIN_COLOUR);
	Send(SCI_SETMARGINTYPEN, 1, SC_MARGIN_NUMBER);
	Send(SCI_SETCARETLINEVISIBLEALWAYS, TRUE);	// 検索の欄にいる間も

	// 折り返した行の端で止まり、もう一度押すと、段落の端へ動く
	constexpr int shift = SCMOD_SHIFT << 16;
	constexpr int control = SCMOD_CTRL << 16;
	Send(SCI_ASSIGNCMDKEY, 'E' | control, SCI_LINECUT);
	Send(SCI_ASSIGNCMDKEY, 'E' | control | shift, SCI_LINEDELETE);
	Send(SCI_ASSIGNCMDKEY, 'I' | control, SCI_LINEDUPLICATE);
	Send(SCI_ASSIGNCMDKEY, SCK_HOME, SCI_VCHOMEWRAP);
	Send(SCI_ASSIGNCMDKEY, SCK_HOME | shift, SCI_VCHOMEWRAPEXTEND);
	Send(SCI_ASSIGNCMDKEY, SCK_END, SCI_LINEENDWRAP);
	Send(SCI_ASSIGNCMDKEY, SCK_END | shift, SCI_LINEENDWRAPEXTEND);
	ApplyStyle();
}

Document::~Document() {
	if (hwnd) {
		DestroyWindow(hwnd);
	}
}

void Document::Reset() {
	path.clear();
	real.clear();
	exact = true;
	format = {};
	Renew();
}

void Document::Renew() {
	Send(SCI_SETDOCPOINTER);	// 行の情報が壊れていても、文書ごと作り直せば使える
	Send(SCI_SETCODEPAGE, SC_CP_UTF8);
	Send(SCI_SETTABWIDTH, tabWidth);
	Send(SCI_SETUSETABS, TRUE);
	Send(SCI_SETTABINDENTS, FALSE);	// オンだと、行頭の空白をタブに作り直す
	SetEol(format.eol);
	reading = {};
}

LRESULT Document::Send(UINT message, WPARAM wParam, LPARAM lParam) const {
	return hwnd ? SendMessageW(hwnd, message, wParam, lParam) : 0;
}

LRESULT CALLBACK Document::Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
	Document &document = *reinterpret_cast<Document *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	const auto pass = [&] { return CallEditor(document.original, window, message, wParam, lParam); };
	switch (message) {
	case WM_MOUSEWHEEL:
		if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) {
			return SendMessageW(GetParent(window), message, wParam, lParam);	// 文字サイズは、すべてのタブで共通
		}
		break;
	case WM_CHAR:
		if (wParam < L' ' || wParam == 0x7F) {
			return 0;	// 改行やタブは WM_KEYDOWN で入る。ここに来るのは、目に見えない制御文字だけ
		}
		break;
	case WM_KEYDOWN:
		if (wParam == VK_RETURN) {
			// 改行と、引き継いだ字下げを、1回で元に戻せるようにする
			document.Send(SCI_BEGINUNDOACTION);
			const LRESULT result = pass();
			document.Send(SCI_ENDUNDOACTION);
			return result;
		}
		if (wParam == VK_TAB && document.Indent(GetKeyState(VK_SHIFT) >= 0)) {
			return 0;
		}
		break;
	case WM_SYSCOLORCHANGE:
	case WM_DPICHANGED_AFTERPARENT: {
		const Reading mark = document.Mark();
		const LRESULT result = pass();
		document.ApplyStyle();
		document.Restore(mark);
		return result;
	}
	case WM_NCDESTROY:
		document.hwnd = nullptr;
		break;
	}
	return pass();
}

bool Document::Notify(const SCNotification &notification) {
	switch (notification.nmhdr.code) {
	case SCN_UPDATEUI:
	case SCN_SAVEPOINTREACHED:
	case SCN_SAVEPOINTLEFT:
		return true;
	case SCN_STYLENEEDED:
		StyleHeadings(notification.position);
		return false;
	case SCN_CHARADDED:
		if (notification.ch == (format.eol == codec::Eol::Cr ? '\r' : '\n')) {
			KeepIndent();
		}
		return false;
	case SCN_MODIFIED:
		if (notification.modificationType & SC_MOD_CONTAINER) {
			// 保存のときに改行をそろえたのを、元に戻したか、やり直した
			SetEol(static_cast<codec::Eol>(notification.modificationType & SC_PERFORMED_UNDO ? notification.token / 4 : notification.token % 4));
			return false;
		}
		if (notification.linesAdded != 0) {
			FitLineNumbers();
		}
		return false;
	}
	return false;
}

void Document::Place(const RECT &area) {
	if (IsRectEmpty(&area)) {
		ShowWindow(hwnd, SW_HIDE);
		return;
	}
	const int width = area.right - area.left;
	const int height = area.bottom - area.top;
	RECT now = {};
	GetWindowRect(hwnd, &now);
	const bool resized = width != now.right - now.left || height != now.bottom - now.top;
	const Reading mark = resized ? Mark() : Reading();
	SetWindowPos(hwnd, nullptr, area.left, area.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	if (resized) {
		Restore(mark);
	}
}

void Document::SetView(const View &value) {
	if (view == value) {
		return;
	}
	const Reading mark = Mark();
	const int left = MulDiv(static_cast<int>(Send(SCI_GETXOFFSET)), value.size, view.size);
	view = value;
	Send(SCI_SETWRAPMODE, view.wrap ? SC_WRAP_CHAR : SC_WRAP_NONE);
	Send(SCI_SETSCROLLWIDTH, 1);	// 横の位置も0に戻る
	ApplyStyle();
	Restore(mark);
	if (!view.wrap) {
		Send(SCI_SETXOFFSET, left);
	}
}

Document::Reading Document::Mark() const {
	Reading mark;
	mark.top = static_cast<int>(Send(SCI_GETFIRSTVISIBLELINE));
	mark.line = static_cast<int>(Send(SCI_DOCLINEFROMVISIBLE, mark.top));
	if (mark.top == reading.top && mark.line == reading.line) {
		return reading;		// 動いていない。割合を求め直すと、幅を続けて変えたときに少しずつずれる
	}
	const int rows = mark.top - static_cast<int>(Send(SCI_VISIBLEFROMDOCLINE, mark.line));
	if (rows > 0) {
		mark.part = static_cast<double>(rows) / static_cast<double>(std::max<LRESULT>(Send(SCI_WRAPCOUNT, mark.line), 1));
	}
	return mark;
}

void Document::Restore(const Reading &mark) {
	const bool finished = FinishWrap();
	// 計算が後から進むときは、Scintillaが上端の行を保つので、行だけを合わせる
	if (finished || Send(SCI_DOCLINEFROMVISIBLE, Send(SCI_GETFIRSTVISIBLELINE)) != mark.line) {
		LRESULT top = Send(SCI_VISIBLEFROMDOCLINE, mark.line);
		if (finished && mark.part > 0) {
			const LRESULT rows = Send(SCI_WRAPCOUNT, mark.line);
			top += std::min<LRESULT>(std::lround(mark.part * static_cast<double>(rows)), rows - 1);
		}
		Send(SCI_SETFIRSTVISIBLELINE, top);
	}
	reading = mark;
	reading.top = static_cast<int>(Send(SCI_GETFIRSTVISIBLELINE));
}

void Document::SetTop(size_t position, LRESULT left) {
	const LRESULT line = Send(SCI_LINEFROMPOSITION, position);
	LRESULT row = 0;		// 折り返した行の中の、何行目か
	if (view.wrap) {
		FinishWrap();		// スクロールバーが出入りすると、幅が変わり、計算し直しになる
		if (FinishWrap()) {
			const auto y = [&](LRESULT at) { return Send(SCI_POINTYFROMPOSITION, 0, at); };
			row = (y(static_cast<LRESULT>(position)) - y(Send(SCI_POSITIONFROMLINE, line))) / Send(SCI_TEXTHEIGHT);
		} else if (const LRESULT top = Send(SCI_GETFIRSTVISIBLELINE); Send(SCI_DOCLINEFROMVISIBLE, top) == line) {
			row = top - Send(SCI_VISIBLEFROMDOCLINE, line);		// 計算が後から進むときは、Scintillaが上端の行を保つので、今のまま
		}
	} else {
		Send(SCI_SETXOFFSET, left);
	}
	Send(SCI_SETFIRSTVISIBLELINE, Send(SCI_VISIBLEFROMDOCLINE, line) + row);
	reading = {};
}

void Document::Settle() const {
	if (hwnd && Send(SCI_GETUNDOTENTATIVE) >= 0) {
		SettleEditor(hwnd);
	}
}

bool Document::FinishWrap() const {
	if (view.wrap && Send(SCI_GETLENGTH) > longText) {
		return false;
	}
	Send(SCI_ENSUREVISIBLE, Send(SCI_GETLINECOUNT) - 1);
	return true;
}

void Document::ApplyStyle() {
	Send(SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(view.font.family.c_str()));
	Send(SCI_STYLESETWEIGHT, STYLE_DEFAULT, view.font.weight);
	Send(SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT, 11 * SC_FONT_SIZE_MULTIPLIER * view.size / 100);
	Send(SCI_STYLESETFORE, STYLE_DEFAULT, Bgr(colors.text));
	Send(SCI_STYLESETBACK, STYLE_DEFAULT, Bgr(colors.body));
	Send(SCI_STYLECLEARALL);
	Send(SCI_STYLESETFORE, STYLE_LINENUMBER, Bgr(colors.subText));
	Send(SCI_STYLESETBACK, STYLE_LINENUMBER, Bgr(colors.body));
	Send(SCI_STYLESETWEIGHT, headingStyle, SC_WEIGHT_BOLD);
	Send(SCI_SETMARGINBACKN, 0, Bgr(colors.body));
	Send(SCI_INDICSETFORE, matchIndicator, Bgr(colors.match));
	Send(SCI_INDICSETFORE, currentIndicator, Bgr(colors.currentMatch));
	ColorEditor(hwnd);

	// 行の高さを、文字の大きさの1.6倍にする
	Send(SCI_SETEXTRAASCENT, 0);
	Send(SCI_SETEXTRADESCENT, 0);
	const double height = 11.0 * view.size / 100 * GetDpiForWindow(hwnd) / 72 * 1.6;
	const int extra = std::max(static_cast<int>(std::lround(height)) - static_cast<int>(Send(SCI_TEXTHEIGHT, 0)), 0);
	Send(SCI_SETEXTRAASCENT, extra / 2);
	Send(SCI_SETEXTRADESCENT, extra - extra / 2);

	Send(SCI_SETMARGINWIDTHN, 0, Scale(hwnd, 12));		// 文字送り中の印を出す所
	Send(SCI_SETMARGINLEFT, 0, LineNumbers() ? Scale(hwnd, 10) : 1);
	FitLineNumbers();

	constexpr LPARAM opaque = 0xFF000000;
	Send(view.cue ? SCI_RESETELEMENTCOLOUR : SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, view.cue ? 0 : opaque | Bgr(colors.currentLine));
	Send(SCI_SETCURSOR, static_cast<WPARAM>(view.cue ? SC_CURSORARROW : SC_CURSORNORMAL));

	Send(SCI_SETVIEWWS, view.symbols ? SCWS_VISIBLEALWAYS : SCWS_INVISIBLE);
	Send(SCI_SETWHITESPACESIZE, static_cast<WPARAM>(Scale(hwnd, 2)));
	Send(SCI_SETWHITESPACEFORE, TRUE, Bgr(colors.symbol));
	Send(SCI_SETVIEWEOL, view.symbols);
	for (const auto &[text, symbol] : { std::pair("\r\n", "↵"), std::pair("\n", "↓"), std::pair("\r", "←"), std::pair(wideSpace, "□") }) {
		const auto key = reinterpret_cast<WPARAM>(text);
		Send(SCI_SETREPRESENTATION, key, reinterpret_cast<LPARAM>(symbol));
		Send(SCI_SETREPRESENTATIONAPPEARANCE, key, SC_REPRESENTATION_COLOUR);
		Send(SCI_SETREPRESENTATIONCOLOUR, key, opaque | Bgr(colors.symbol));
	}
	if (!view.symbols) {
		Send(SCI_CLEARREPRESENTATION, reinterpret_cast<WPARAM>(wideSpace));		// 改行のものは消さない。Scintillaは、制御文字のものが、いつもあるとみなしている
	}
}

bool Document::HasHeadings() const {
	const std::wstring type = path.substr(std::min(path.rfind(L'.'), path.size()));
	return path.empty() || lstrcmpiW(type.c_str(), L".txt") == 0 || lstrcmpiW(type.c_str(), L".md") == 0;
}

void Document::StyleHeadings(LRESULT end) {
	int line = static_cast<int>(Send(SCI_LINEFROMPOSITION, Send(SCI_GETENDSTYLED)));
	LRESULT start = Send(SCI_POSITIONFROMLINE, line);
	Send(SCI_STARTSTYLING, start);
	const bool headings = HasHeadings() && Send(SCI_GETLENGTH) <= longText;
	for (LRESULT next = end; start < end; start = next, line++) {
		// メモリーが足りずに行の情報が壊れていると、次の行へ進まないことがある
		next = headings ? Send(SCI_POSITIONFROMLINE, line + 1) : end;
		next = next > start ? next : end;
		const bool heading = headings && StartsHeading(Range(start, std::min(start + 9, next)));		// # が6つと、全角の空白
		Send(SCI_SETSTYLING, next - start, heading ? headingStyle : 0);
	}
}

void Document::FitLineNumbers() {
	const std::string digits(std::max<size_t>(std::to_string(Send(SCI_GETLINECOUNT)).size(), 3), '9');
	const LRESULT width = LineNumbers() ? Send(SCI_TEXTWIDTH, STYLE_LINENUMBER, reinterpret_cast<LPARAM>(digits.c_str())) + Scale(hwnd, 6) : 0;
	if (width != Send(SCI_GETMARGINWIDTHN, 1)) {
		Send(SCI_SETMARGINWIDTHN, 1, width);
	}
	Send(SCI_TEXTHEIGHT, 0);	// 変えた書式と幅を、すぐに反映させる。後回しだと、古い幅で折り返される
}

void Document::SetEol(codec::Eol eol) {
	format.eol = eol;
	Send(SCI_SETEOLMODE, EolMode(eol));		// 新しく打つ改行と、貼り付けた文字の改行もそろう
}

void Document::KeepIndent() {
	const LRESULT line = Send(SCI_LINEFROMPOSITION, Send(SCI_GETCURRENTPOS));
	if (line == 0 || Send(SCI_GETSELECTIONS) != 1) {
		return;
	}
	const std::string before = Range(Send(SCI_POSITIONFROMLINE, line - 1), Send(SCI_GETLINEENDPOSITION, line - 1));
	size_t length = 0;
	while (length < before.size()) {
		if (before[length] == ' ' || before[length] == '\t') {
			length++;
		} else if (before.compare(length, 3, wideSpace) == 0) {
			length += 3;
		} else {
			break;
		}
	}
	Send(SCI_ADDTEXT, length, reinterpret_cast<LPARAM>(before.data()));
}

bool Document::Indent(bool forward) {
	const LRESULT count = Send(SCI_GETSELECTIONS);
	const LRESULT start = Send(SCI_GETSELECTIONNSTART, 0);
	const LRESULT end = Send(SCI_GETSELECTIONNEND, count - 1);
	LRESULT first = Send(SCI_LINEFROMPOSITION, start);
	LRESULT last = Send(SCI_LINEFROMPOSITION, end);
	const bool lines = count == 1 && first != last;
	if (forward && !lines) {
		return false;
	}
	const bool upward = Send(SCI_GETCURRENTPOS) == start;
	if (first > last) {
		std::swap(first, last);		// 矩形選択を、下から上へ広げたとき
	} else if (lines && end == Send(SCI_POSITIONFROMLINE, last)) {
		last--;						// 選んだ所が、行の先頭で終わっている
	}
	Send(SCI_BEGINUNDOACTION);
	for (LRESULT line = last; line >= first; line--) {
		const LRESULT head = Send(SCI_POSITIONFROMLINE, line);
		if (forward) {
			if (head < Send(SCI_GETLINEENDPOSITION, line)) {
				Send(SCI_INSERTTEXT, head, reinterpret_cast<LPARAM>("\t"));
			}
			continue;
		}
		LRESULT spaces = 0;
		while (spaces < tabWidth && Send(SCI_GETCHARAT, head + spaces) == ' ') {
			spaces++;
		}
		Send(SCI_DELETERANGE, head, Send(SCI_GETCHARAT, head) == '\t' ? 1 : spaces);
	}
	Send(SCI_ENDUNDOACTION);
	if (lines) {
		// 続けて押せるよう、行を丸ごと選んでおく
		const LRESULT top = Send(SCI_POSITIONFROMLINE, first);
		const LRESULT bottom = Send(SCI_POSITIONFROMLINE, last + 1);
		Send(SCI_SETANCHOR, upward ? bottom : top);
		Send(SCI_SETCURRENTPOS, upward ? top : bottom);
	}
	return true;
}

std::string Document::Range(LRESULT start, LRESULT end) const {
	std::string text(static_cast<size_t>(end - start), '\0');
	Sci_TextRangeFull range = { { static_cast<Sci_Position>(start), static_cast<Sci_Position>(end) }, text.data() };
	Send(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range));	// 終わりのNULは、文字列の終わりに重なる
	return text;
}

DWORD Document::Open(const std::wstring &name, std::optional<codec::Encoding> encoding) try {
	std::string bytes;
	std::wstring found;
	Stamp stamp;
	{
		const File file(name, GENERIC_READ, shareAll, OPEN_EXISTING);
		stamp = StampOf(file).value_or(Stamp());		// 読む前に調べる。読んでいる間の変更を、後で見つけられるように
		if (const DWORD error = ReadAll(file, bytes)) {
			return error;
		}
		found = FinalPath(file);
	}
	const codec::Decoded decoded = codec::Decode(std::move(bytes), encoding, windowsCp932);
	const std::string &text = decoded.text;
	// 今の本文を消す前に、入れる場所（文字と書式）を確保する。SCI_ALLOCATE は、途中で失敗すると、今の本文を壊すので、先に取れるかを試す
	::operator delete(::operator new(text.size() * 2));
	Send(SCI_SETSTATUS, SC_STATUS_OK);
	Send(SCI_ALLOCATE, text.size());
	if (Send(SCI_GETSTATUS) != SC_STATUS_OK) {
		Send(SCI_SETSTATUS, SC_STATUS_OK);
		return ERROR_NOT_ENOUGH_MEMORY;
	}
	Rename(name);
	real = std::move(found);
	seen = stamp;
	lost = false;
	exact = decoded.exact;
	reading = {};
	format = decoded.format;
	SetEol(format.eol);
	Send(SCI_SETREADONLY, FALSE);
	Send(SCI_SETUNDOCOLLECTION, FALSE);
	Send(SCI_CLEARALL);
	Send(SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
	if (Send(SCI_GETSTATUS) != SC_STATUS_OK) {
		Send(SCI_SETSTATUS, SC_STATUS_OK);
		Reset();
		FitLineNumbers();
		return ERROR_NOT_ENOUGH_MEMORY;
	}
	Send(SCI_SETUNDOCOLLECTION, TRUE);
	Send(SCI_EMPTYUNDOBUFFER);
	Send(SCI_SETSAVEPOINT);
	Send(SCI_SETSCROLLWIDTH, 1);
	Send(SCI_SETREADONLY, !exact);
	FitLineNumbers();
	return ERROR_SUCCESS;
} catch (const std::bad_alloc &) {
	return ERROR_NOT_ENOUGH_MEMORY;		// 大きすぎるファイルで、ほかのタブの本文まで失わない
}

void Document::Rename(const std::wstring &name) {
	const bool before = HasHeadings();
	path = name;
	if (HasHeadings() != before) {
		Send(SCI_COLOURISE, 0, -1);
	}
}

void Document::SetPath(const std::wstring &name) {
	Rename(name);
	real.clear();
}

void Document::Refill(std::string_view text) {
	Renew();
	Send(SCI_SETSTATUS, SC_STATUS_OK);
	Send(SCI_SETUNDOCOLLECTION, FALSE);
	Send(SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
	Send(SCI_SETUNDOCOLLECTION, TRUE);
	Send(SCI_SETUNDOSAVEPOINT, static_cast<WPARAM>(-1));	// 未保存のままにする
	FitLineNumbers();
}

Document::Saved Document::Save(const std::wstring &name, const codec::Format &value) try {
	Saved saved;
	if (!exact) {
		saved.error = ERROR_NO_UNICODE_TRANSLATION;
		return saved;
	}
	const char *const body = reinterpret_cast<const char *>(Send(SCI_GETCHARACTERPOINTER));
	if (!body) {	// 本文を1つにつなげる場所を取れなかった
		saved.error = ERROR_NOT_ENOUGH_MEMORY;
		return saved;
	}
	const std::string_view text(body, static_cast<size_t>(Send(SCI_GETLENGTH)));
	const bool unify = value.eol != format.eol;
	const std::string unified = unify ? codec::WithEol(text, value.eol) : std::string();
	const codec::Encoded encoded = codec::Encode(unify ? std::string_view(unified) : text, value, windowsCp932);
	if (encoded.missing > 0) {
		saved.missing = encoded.missing;
		saved.first = unify ? codec::Encode(text, value, windowsCp932).first : encoded.first;	// 今の本文での位置
		return saved;
	}
	static_cast<Stored &>(saved) = Store(name, encoded.bytes);
	if (saved.error) {
		return saved;
	}
	if (real.empty() || path != name) {
		real = RealPath(name);
	}
	seen = StampOf(name).value_or(Stamp());
	lost = false;
	Rename(name);
	if (unify) {
		// 元に戻したときに改行の種類も戻せるよう、前と後の種類を履歴に残す
		Send(SCI_BEGINUNDOACTION);
		Send(SCI_ADDUNDOACTION, static_cast<int>(format.eol) * 4 + static_cast<int>(value.eol), UNDO_NONE);
		Send(SCI_CONVERTEOLS, EolMode(value.eol));
		Send(SCI_ENDUNDOACTION);
	}
	format = value;
	SetEol(format.eol);
	Send(SCI_SETSAVEPOINT);
	return saved;
} catch (const std::bad_alloc &) {
	Saved saved;
	saved.error = ERROR_NOT_ENOUGH_MEMORY;
	return saved;
}

std::wstring Document::Name() const {
	return path.empty() ? L"無題" : path.substr(path.rfind(L'\\') + 1);
}

bool Document::Plain() const {
	const auto *const body = reinterpret_cast<const char *>(Send(SCI_GETCHARACTERPOINTER));		// メモリーが足りないと空
	return body && std::all_of(body, body + Send(SCI_GETLENGTH), [](char each) { return static_cast<unsigned char>(each) < 0x80; });
}

bool Document::Modified() const {
	return Send(SCI_GETMODIFY) && !Blank();
}

bool Document::Blank() const {
	return path.empty() && Send(SCI_GETLENGTH) == 0;
}

std::wstring Document::RealPath(const std::wstring &name) {
	const File file(name, 0, shareAll, OPEN_EXISTING);
	return file ? FinalPath(file) : std::wstring();
}

bool Document::IsFile(const std::wstring &name, const std::wstring &nameReal) const {
	return !path.empty() && (SamePath(path, name) || (!real.empty() && SamePath(real, nameReal)));
}

int Document::Line() const {
	return static_cast<int>(Send(SCI_LINEFROMPOSITION, Send(SCI_GETCURRENTPOS))) + 1;
}

int Document::Column() const {
	const LRESULT position = Send(SCI_GETCURRENTPOS);
	return codec::Column(Range(Send(SCI_POSITIONFROMLINE, Send(SCI_LINEFROMPOSITION, position)), position), tabWidth);
}

bool Document::Overtype() const {
	return Send(SCI_GETOVERTYPE) != 0;
}

void Document::GoToLine(int line) {
	const LRESULT start = Send(SCI_POSITIONFROMLINE, std::clamp<LRESULT>(line, 1, Send(SCI_GETLINECOUNT)) - 1);
	Select(start, start);
}

int Document::FindHeading(int line, bool forward) const {
	const auto body = reinterpret_cast<const char *>(Send(SCI_GETCHARACTERPOINTER));	// メモリーが足りないと空
	if (!body || !HasHeadings()) {
		return -1;
	}
	// 前を探すときも、先頭から見ていき、最後に見つけたものを返す
	const std::string_view text(body, static_cast<size_t>(forward ? Send(SCI_GETLENGTH) : Send(SCI_POSITIONFROMLINE, line)));
	size_t found = text.npos;
	size_t at = forward ? static_cast<size_t>(Send(SCI_POSITIONFROMLINE, line + 1)) : 0;		// 次の行がなければ、とても大きな数になる
	while (at < text.size() && (found == text.npos || !forward)) {
		found = StartsHeading(text.substr(at)) ? at : found;
		at = std::min(text.find_first_of("\r\n", at), text.size()) + 1;
	}
	return found == text.npos ? -1 : static_cast<int>(Send(SCI_LINEFROMPOSITION, found));
}

void Document::BringCaret(int line) {
	const LRESULT row = Send(SCI_VISIBLEFROMDOCLINE, Send(SCI_LINEFROMPOSITION, Send(SCI_GETCURRENTPOS))) - Send(SCI_GETFIRSTVISIBLELINE);
	if (row < 0 || row >= Send(SCI_LINESONSCREEN)) {
		Send(SCI_SETEMPTYSELECTION, Send(SCI_POSITIONFROMLINE, line));
	}
}

void Document::GoTo(size_t position) {
	Select(static_cast<LRESULT>(position), Send(SCI_POSITIONAFTER, position));
}

void Document::Select(LRESULT start, LRESULT end) {
	// 長い本文でも、折り返しの計算を待つ。後から進むと、選んだ所が窓の外へ押し出される
	Send(SCI_ENSUREVISIBLE, Send(SCI_GETLINECOUNT) - 1);
	Send(SCI_SETSEL, start, end);
}
