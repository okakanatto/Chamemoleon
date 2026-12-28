#include "TextCodec.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace codec {

namespace {

constexpr char32_t unreadable = 0xFFFD;	// 読めなかった所に入れる文字

struct Char {
	char32_t code;
	size_t length;	// 誤りなら、読み飛ばす長さ
	bool valid;
};

// at から始まる1文字を読む
Char ReadUtf8(std::string_view text, size_t at) {
	const auto byte = [&](size_t i) -> unsigned { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u; };
	const unsigned head = byte(at);
	if (head < 0x80) {
		return { head, 1, true };
	}
	// 2バイト目の範囲を絞り、余分に長い書き方、サロゲート、U+10FFFFより後を除く
	unsigned low = head == 0xE0 ? 0xA0 : head == 0xF0 ? 0x90 : 0x80;
	unsigned high = head == 0xED ? 0x9F : head == 0xF4 ? 0x8F : 0xBF;
	const size_t length = head < 0xC2 || head > 0xF4 ? 1 : head < 0xE0 ? 2 : head < 0xF0 ? 3 : 4;
	if (length == 1) {
		return { unreadable, 1, false };
	}
	char32_t code = head & (0x7Fu >> length);
	for (size_t i = 1; i < length; i++) {
		const unsigned next = byte(at + i);
		if (next < low || next > high) {
			return { unreadable, i, false };
		}
		code = code << 6 | (next & 0x3F);
		low = 0x80;
		high = 0xBF;
	}
	return { code, length, true };
}

void AppendUtf8(std::string &out, char32_t code) {
	if (code < 0x80) {
		out += static_cast<char>(code);
		return;
	}
	if (code < 0x800) {
		out += static_cast<char>(0xC0 | code >> 6);
	} else {
		if (code < 0x10000) {
			out += static_cast<char>(0xE0 | code >> 12);
		} else {
			out += static_cast<char>(0xF0 | code >> 18);
			out += static_cast<char>(0x80 | (code >> 12 & 0x3F));
		}
		out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
	}
	out += static_cast<char>(0x80 | (code & 0x3F));
}

void AppendUtf16(std::u16string &out, char32_t code) {
	if (code < 0x10000) {
		out += static_cast<char16_t>(code);
	} else {
		out += static_cast<char16_t>(0xD800 + ((code - 0x10000) >> 10));
		out += static_cast<char16_t>(0xDC00 + (code & 0x3FF));
	}
}

bool IsUtf8(std::string_view text) {
	for (size_t at = 0; at < text.size();) {
		const Char c = ReadUtf8(text, at);
		if (!c.valid) {
			return false;
		}
		at += c.length;
	}
	return true;
}

// BOMのないUTF-16らしい並びか。英数字と改行は、2バイトの片方が0になる
bool LooksUtf16(std::string_view bytes) {
	size_t ascii[2] = {};	// 0が後ろに来るものと、前に来るもの
	for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
		const bool front = bytes[i] == '\0';
		const char other = bytes[front ? i + 1 : i];
		if ((front || bytes[i + 1] == '\0') && ((other >= ' ' && other <= '~') || other == '\t' || other == '\r' || other == '\n')) {
			ascii[front]++;
		}
	}
	return !bytes.empty() && bytes.size() % 2 == 0 && std::max(ascii[0], ascii[1]) * 4 >= bytes.size();
}

std::string RepairUtf8(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t at = 0; at < text.size();) {
		const Char c = ReadUtf8(text, at);
		AppendUtf8(out, c.code);
		at += c.length;
	}
	return out;
}

std::string ToUtf8(std::u16string_view text, bool &exact) {
	std::string out;
	out.reserve(text.size() * 3);
	for (size_t i = 0; i < text.size(); i++) {
		char32_t code = text[i];
		if (code >= 0xD800 && code < 0xE000) {
			const char16_t next = i + 1 < text.size() ? text[i + 1] : u'\0';
			if (code < 0xDC00 && next >= 0xDC00 && next < 0xE000) {
				code = 0x10000 + ((code - 0xD800) << 10) + (next - 0xDC00);
				i++;
			} else {
				code = unreadable;
				exact = false;
			}
		}
		AppendUtf8(out, code);
	}
	return out;
}

std::string_view Bom(Encoding encoding) {
	switch (encoding) {
	case Encoding::Utf8: return "\xEF\xBB\xBF";
	case Encoding::Utf16Le: return "\xFF\xFE";
	case Encoding::Utf16Be: return "\xFE\xFF";
	default: return {};
	}
}

// 見た目が同じ文字がShift_JISにあれば、それに置き換える
char32_t ToShiftJisForm(char32_t code) {
	switch (code) {
	case 0x301C: return 0xFF5E;	// 〜
	case 0x2212: return 0xFF0D;	// −
	case 0x2016: return 0x2225;	// ‖
	case 0x2014: return 0x2015;	// —
	case 0x00A2: return 0xFFE0;	// ¢
	case 0x00A3: return 0xFFE1;	// £
	case 0x00AC: return 0xFFE2;	// ¬
	case 0x00A0: return ' ';	// 改行しない空白
	default: return code;
	}
}

Eol MostUsedEol(std::string_view text) {
	size_t crLf = 0, lf = 0, cr = 0;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] == '\n') {
			lf++;
		} else if (text[i] == '\r') {
			if (i + 1 < text.size() && text[i + 1] == '\n') {
				crLf++;
				i++;
			} else {
				cr++;
			}
		}
	}
	if (crLf >= lf && crLf >= cr) {
		return Eol::CrLf;
	}
	return lf >= cr ? Eol::Lf : Eol::Cr;
}

// 既定の本文のフォント（BIZ UDゴシック）で、全角の幅になる文字
bool IsWide(char32_t code) {
	struct Range {
		char32_t first, last;
	};
	static constexpr Range wide[] = {
		{ 0xA7, 0xA8 }, { 0xB0, 0xB1 }, { 0xB4, 0xB4 }, { 0xB6, 0xB6 }, { 0xD7, 0xD7 }, { 0xF7, 0xF7 },
		{ 0x386, 0x45F },		// ギリシャ文字、キリル文字
		{ 0x1100, 0x115F },		// ハングルの部品
		{ 0x2010, 0x2010 }, { 0x2015, 0x2019 }, { 0x201C, 0x201D }, { 0x2020, 0x2021 }, { 0x2025, 0x2033 }, { 0x203B, 0x203B },
		{ 0x2103, 0x2103 }, { 0x2116, 0x2121 }, { 0x212B, 0x212B }, { 0x2160, 0x2193 }, { 0x21D2, 0x21D4 },
		{ 0x2200, 0x2203 }, { 0x2207, 0x2208 }, { 0x220B, 0x2211 }, { 0x221A, 0x2225 }, { 0x2227, 0x223D }, { 0x2252, 0x2261 },
		{ 0x2266, 0x226B }, { 0x2282, 0x2283 }, { 0x2286, 0x2287 }, { 0x22A5, 0x22BF },
		{ 0x2312, 0x25A1 }, { 0x25B2, 0x25B3 }, { 0x25BC, 0x25BD }, { 0x25C6, 0x25C7 }, { 0x25CB, 0x25CF }, { 0x25EF, 0x2653 },
		{ 0x2668, 0x2668 }, { 0x266A, 0x266A }, { 0x266D, 0x266D }, { 0x266F, 0x27BF },
		{ 0x2B05, 0xFAFF },		// かな、漢字、ハングル、外字
		{ 0xFE10, 0xFE6F }, { 0xFF01, 0xFF60 }, { 0xFFE0, 0xFFE6 },
		{ 0x10000, 0x10FFFF },	// 絵文字、残りの漢字
	};
	const Range *const found = std::lower_bound(std::begin(wide), std::end(wide), code,
		[](const Range &range, char32_t value) { return range.last < value; });
	return found != std::end(wide) && found->first <= code;
}

}

const wchar_t *EncodingName(const Format &format) {
	switch (format.encoding) {
	case Encoding::Utf8: return format.bom ? L"UTF-8（BOMあり）" : L"UTF-8";
	case Encoding::Utf16Le: return format.bom ? L"UTF-16" : L"UTF-16（BOMなし）";
	case Encoding::Utf16Be: return format.bom ? L"UTF-16BE" : L"UTF-16BE（BOMなし）";
	default: return L"Shift_JIS";
	}
}

const wchar_t *EolName(Eol eol) {
	return eol == Eol::CrLf ? L"CRLF" : eol == Eol::Lf ? L"LF" : L"CR";
}

Decoded Decode(std::string bytes, std::optional<Encoding> chosen, const Cp932 &cp932) {
	Decoded decoded;
	Format &format = decoded.format;
	const auto isUtf16 = [](Encoding encoding) { return encoding == Encoding::Utf16Le || encoding == Encoding::Utf16Be; };

	format.encoding = chosen.value_or(Encoding::Utf8);
	for (const Encoding encoding : { Encoding::Utf8, Encoding::Utf16Le, Encoding::Utf16Be }) {
		const bool allowed = !chosen || *chosen == encoding || (isUtf16(*chosen) && isUtf16(encoding));
		if (allowed && bytes.starts_with(Bom(encoding))) {
			format.encoding = encoding;
			format.bom = true;
		}
	}
	if (!chosen && !format.bom && LooksUtf16(bytes)) {
		format.encoding = Encoding::ShiftJis;	// 英数字だけだと、UTF-8としても正しく読めてしまう
		decoded.exact = false;
	}

	if (format.encoding == Encoding::Utf8) {
		bytes.erase(0, format.bom ? Bom(format.encoding).size() : 0);
		if (IsUtf8(bytes)) {
			decoded.text = std::move(bytes);
		} else if (chosen || format.bom) {
			decoded.text = RepairUtf8(bytes);
			decoded.exact = false;
		} else {
			format.encoding = Encoding::ShiftJis;
		}
	}
	if (format.encoding == Encoding::ShiftJis) {
		std::u16string wide;
		if (!cp932.toUtf16(bytes, true, wide)) {
			decoded.exact = false;
			cp932.toUtf16(bytes, false, wide);
		}
		decoded.text = ToUtf8(wide, decoded.exact);
	} else if (isUtf16(format.encoding)) {
		const size_t start = format.bom ? Bom(format.encoding).size() : 0;
		const size_t high = format.encoding == Encoding::Utf16Be ? 0 : 1;	// 上の桁があるのは、2バイトのどちらか
		std::u16string wide((bytes.size() - start) / 2, u'\0');
		for (size_t i = 0; i < wide.size(); i++) {
			const auto byte = [&](size_t offset) { return static_cast<unsigned char>(bytes[start + i * 2 + offset]); };
			wide[i] = static_cast<char16_t>(byte(high) << 8 | byte(1 - high));
		}
		decoded.text = ToUtf8(wide, decoded.exact);
		if ((bytes.size() - start) % 2 != 0) {
			AppendUtf8(decoded.text, unreadable);
			decoded.exact = false;
		}
	}
	format.eol = MostUsedEol(decoded.text);
	return decoded;
}

Encoded Encode(std::string_view text, const Format &format, const Cp932 &cp932) {
	Encoded encoded;
	if (format.bom) {
		encoded.bytes = Bom(format.encoding);
	}
	if (format.encoding == Encoding::Utf8) {
		encoded.bytes += text;
		return encoded;
	}

	const bool shiftJis = format.encoding == Encoding::ShiftJis;
	std::u16string wide;
	wide.reserve(text.size());
	bool valid = true;
	for (size_t at = 0; at < text.size();) {
		const Char c = ReadUtf8(text, at);
		AppendUtf16(wide, shiftJis ? ToShiftJisForm(c.code) : c.code);
		valid = valid && c.valid;
		at += c.length;
	}
	if (valid && !shiftJis) {
		encoded.bytes.reserve(encoded.bytes.size() + wide.size() * 2);
		for (const char16_t c : wide) {
			const char low = static_cast<char>(c & 0xFF), high = static_cast<char>(c >> 8);
			encoded.bytes += format.encoding == Encoding::Utf16Be ? high : low;
			encoded.bytes += format.encoding == Encoding::Utf16Be ? low : high;
		}
		return encoded;
	}
	if (valid && cp932.fromUtf16(wide, encoded.bytes)) {
		return encoded;
	}

	// 表せない文字を、1文字ずつ探す
	encoded.bytes.clear();
	std::string bytes;
	for (size_t at = 0; at < text.size();) {
		const Char c = ReadUtf8(text, at);
		wide.clear();
		AppendUtf16(wide, ToShiftJisForm(c.code));
		if (c.valid && (!shiftJis || cp932.fromUtf16(wide, bytes))) {
			encoded.bytes += bytes;
		} else if (encoded.missing++ == 0) {
			encoded.first = at;
		}
		at += c.length;
	}
	if (encoded.missing > 0) {
		encoded.bytes.clear();
	}
	return encoded;
}

std::string WithEol(std::string_view text, Eol eol) {
	const std::string_view mark = eol == Eol::CrLf ? "\r\n" : eol == Eol::Lf ? "\n" : "\r";
	std::string out;
	out.reserve(text.size() + text.size() / 16);
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] != '\r' && text[i] != '\n') {
			out += text[i];
			continue;
		}
		out += mark;
		if (text.substr(i, 2) == "\r\n") {
			i++;
		}
	}
	return out;
}

int Column(std::string_view before, int tabWidth) {
	int width = 0;
	for (size_t at = 0; at < before.size();) {
		const Char c = ReadUtf8(before, at);
		width += c.code == '\t' ? tabWidth - width % tabWidth : IsWide(c.code) ? 2 : 1;
		at += c.length;
	}
	return width + 1;
}

}
