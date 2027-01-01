#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#define DOCTEST_CONFIG_TREAT_CHAR_STAR_AS_STRING
#include <doctest/doctest.h>

#include "core/TextCodec.hpp"

#include <chrono>
#include <cstdio>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>

using codec::Encoding;
using codec::Eol;
using codec::Format;
using namespace std::string_literals;	// "…"s は、途中のNULも文字列に含める

#ifdef _WIN32
#include "app/Cp932.hpp"
static constexpr const codec::Cp932 &cp932 = windowsCp932;
#else
#include <iconv.h>

static bool Iconv(const char *to, const char *from, std::string_view in, bool strict, std::string &out) {
	const iconv_t converter = iconv_open(to, from);
	REQUIRE(converter != reinterpret_cast<iconv_t>(-1));
	out.assign(in.size() * 4, '\0');
	char *read = const_cast<char *>(in.data());
	char *write = out.data();
	size_t left = in.size(), room = out.size();
	bool ok = true;
	while (left > 0 && iconv(converter, &read, &left, &write, &room) == static_cast<size_t>(-1)) {
		ok = false;
		if (strict) {
			break;
		}
		*write++ = '\xFB';	// 読めないバイトは「・」にする
		*write++ = '\x30';
		room -= 2;
		read++;
		left--;
	}
	out.resize(out.size() - room);
	iconv_close(converter);
	return ok;
}

static bool ToUtf16(std::string_view bytes, bool strict, std::u16string &out) {
	std::string wide;
	const bool ok = Iconv("UTF-16LE", "CP932", bytes, strict, wide);
	out.clear();
	for (size_t i = 0; i < wide.size(); i += 2) {
		out += static_cast<char16_t>(static_cast<unsigned char>(wide[i]) | static_cast<unsigned char>(wide[i + 1]) << 8);
	}
	return ok || !strict;
}

static bool FromUtf16(std::u16string_view text, std::string &out) {
	const std::string_view wide(reinterpret_cast<const char *>(text.data()), text.size() * 2);
	std::string back;
	// iconvは ¥ を \ に置き換えるので、元の文字に戻るものだけを通す
	return Iconv("CP932", "UTF-16LE", wide, true, out) && Iconv("UTF-16LE", "CP932", out, true, back) && back == wide;
}

static constexpr codec::Cp932 cp932 = { ToUtf16, FromUtf16 };
#endif

static codec::Decoded Decode(const std::string &bytes, std::optional<Encoding> chosen = std::nullopt) {
	return codec::Decode(bytes, chosen, cp932);
}

static codec::Encoded Encode(std::string_view text, Encoding encoding, bool bom = false) {
	return codec::Encode(text, { encoding, bom, Eol::CrLf }, cp932);
}

// 期待どおりに読め、そのまま書くと元のバイトに戻る
static void CheckSame(const std::string &bytes, const std::string &text, const Format &format, std::optional<Encoding> chosen = std::nullopt) {
	CAPTURE(text);
	const codec::Decoded decoded = Decode(bytes, chosen);
	CHECK(decoded.text == text);
	CHECK(decoded.format.encoding == format.encoding);
	CHECK(decoded.format.bom == format.bom);
	CHECK(decoded.format.eol == format.eol);
	CHECK(decoded.exact);
	const codec::Encoded encoded = codec::Encode(decoded.text, decoded.format, cp932);
	CHECK(encoded.bytes == bytes);
	CHECK(encoded.missing == 0);
}

// text と読めるが、元の内容には戻せない
static void CheckBroken(const std::string &bytes, const std::string &text, std::optional<Encoding> chosen) {
	CAPTURE(text);
	const codec::Decoded decoded = Decode(bytes, chosen);
	CHECK(decoded.text == text);
	CHECK_FALSE(decoded.exact);
}

static void CheckMissing(const codec::Encoded &encoded, int missing, size_t first) {
	CHECK(encoded.missing == missing);
	CHECK(encoded.first == first);
	CHECK(encoded.bytes.empty());
}

TEST_CASE("文字コードを見分け、保存すると元のバイトに戻る") {
	const std::string text = "議題:A\r\n・𠮷\r\n";
	CheckSame(text, text, { Encoding::Utf8, false, Eol::CrLf });
	CheckSame("\xEF\xBB\xBF" + text, text, { Encoding::Utf8, true, Eol::CrLf });
	CheckSame("\xFF\xFE\x70\x8B\x4C\x98:\0A\0\r\0\n\0\xFB\x30\x42\xD8\xB7\xDF"s, "議題:A\r\n・𠮷", { Encoding::Utf16Le, true, Eol::CrLf });
	CheckSame("\xFE\xFF\x8B\x70\x98\x4C\0:\0A\0\r\0\n\x30\xFB\xD8\x42\xDF\xB7"s, "議題:A\r\n・𠮷", { Encoding::Utf16Be, true, Eol::CrLf });
	CheckSame("\x8B\x63\x91\xE8:A\r\n\x81\x45\xB6\xC5\r\n", "議題:A\r\n・ｶﾅ\r\n", { Encoding::ShiftJis, false, Eol::CrLf });
	CheckSame("plain\r\n", "plain\r\n", { Encoding::Utf8, false, Eol::CrLf });
}

TEST_CASE("空のファイルと、BOMだけのファイル") {
	CheckSame("", "", {});
	CheckSame("\xEF\xBB\xBF", "", { Encoding::Utf8, true, Eol::CrLf });
	CheckSame("\xFF\xFE", "", { Encoding::Utf16Le, true, Eol::CrLf });
	CheckSame("\xFE\xFF", "", { Encoding::Utf16Be, true, Eol::CrLf });
	for (const Encoding encoding : { Encoding::Utf8, Encoding::Utf16Le, Encoding::Utf16Be, Encoding::ShiftJis }) {
		CheckSame("", "", { encoding, false, Eol::CrLf }, encoding);
	}
	// BOMが2つあれば、2つ目は本文
	CheckSame("\xEF\xBB\xBF\xEF\xBB\xBF", "\xEF\xBB\xBF", { Encoding::Utf8, true, Eol::CrLf });
}

TEST_CASE("NUL文字も、そのまま通す") {
	CheckSame("a\0あ\0"s, "a\0あ\0"s, { Encoding::Utf8, false, Eol::CrLf });
	CheckSame("a\0\x82\xA0\0"s, "a\0あ\0"s, { Encoding::ShiftJis, false, Eol::CrLf });
	CheckSame("\xFF\xFE\0\0\x42\x30"s, "\0あ"s, { Encoding::Utf16Le, true, Eol::CrLf });
}

TEST_CASE("改行コードは、いちばん多いもの。混ざっていても、末尾になくても、そのまま保つ") {
	const auto check = [](const std::string &text, Eol eol) {
		CheckSame(text, text, { Encoding::Utf8, false, eol });
		CheckSame("\x82\xA0" + text, "あ" + text, { Encoding::ShiftJis, false, eol });
	};
	check("a\r\nb\nc\nd", Eol::Lf);
	check("a\r\nb\r\nc\nd\re", Eol::CrLf);
	check("a\rb\rc\n", Eol::Cr);
	check("a\n\r\r\n", Eol::CrLf);	// 1つずつ
	check("a\n\rb", Eol::Lf);		// 1つずつ
	check("a\r", Eol::Cr);
	check("a", Eol::CrLf);
}

TEST_CASE("文字コードを選んで読む") {
	// BOMのないUTF-16。選んだ方で読む
	CheckSame("\xE5\x65\x2C\x67\n\0"s, "日本\n", { Encoding::Utf16Le, false, Eol::Lf }, Encoding::Utf16Le);
	CheckSame("\x65\xE5\x67\x2C\0\n"s, "日本\n", { Encoding::Utf16Be, false, Eol::Lf }, Encoding::Utf16Be);
	// BOMがあれば、逆を選んでもBOMに従う
	CheckSame("\xFE\xFF\x65\xE5"s, "日", { Encoding::Utf16Be, true, Eol::CrLf }, Encoding::Utf16Le);
	CheckSame("\xFF\xFE\xE5\x65"s, "日", { Encoding::Utf16Le, true, Eol::CrLf }, Encoding::Utf16Be);

	CheckSame("\xEF\xBB\xBF日", "日", { Encoding::Utf8, true, Eol::CrLf }, Encoding::Utf8);
	CheckSame("\x93\xFA", "日", { Encoding::ShiftJis, false, Eol::CrLf }, Encoding::ShiftJis);
	CheckSame("abc", "abc", { Encoding::ShiftJis, false, Eol::CrLf }, Encoding::ShiftJis);
	CheckBroken("\x93\xFA\x96\x7B", "\uFFFD\uFFFD\uFFFD{", Encoding::Utf8);
}

TEST_CASE("判別できなければ、Shift_JISとして最後まで読み、書き込みを禁じる") {
	for (const std::string &broken : { "\xFF"s, "\xFD"s, "\xA0"s, "\x85\x40"s, "\x82"s, "\x82\xA0\x81"s, "\xEF\xBC"s }) {
		const codec::Decoded decoded = Decode("a\n" + broken);
		CHECK_FALSE(decoded.exact);
		CHECK(decoded.format.encoding == Encoding::ShiftJis);
		CHECK(decoded.format.eol == Eol::Lf);
		CHECK(decoded.text.starts_with("a\n"));
		CHECK(Decode(decoded.text, Encoding::Utf8).exact);	// 本文は、必ず正しいUTF-8
	}
}

TEST_CASE("BOMのないUTF-16らしければ、書き込みを禁じる。選べば読める") {
	for (const std::string text : { "name=1\r\npath=C:\\a", "a", "日本\r\n", "品名,数\r\nりんご,10\r\nx,2\r\n" }) {
		CAPTURE(text);
		for (const Encoding encoding : { Encoding::Utf16Le, Encoding::Utf16Be }) {
			const std::string bytes = Encode(text, encoding).bytes;
			CHECK_FALSE(Decode(bytes).exact);
			CheckSame(bytes, text, { encoding, false, Eol::CrLf }, encoding);
		}
	}
	// NULが混ざっているだけのもの
	for (const std::string &text : { "name\0value\0日本\0"s, "AB\0\0CD\0\0"s, "\0\0\0\0"s }) {
		CheckSame(text, text, { Encoding::Utf8, false, Eol::CrLf });
	}
}

TEST_CASE("UTF-8の誤り") {
	CheckBroken("日本\xE8\xAA", "日本\uFFFD", Encoding::Utf8);			// 途中で切れた
	CheckBroken("\xEF\xBB\xBF" "a\xF0\x9F\x98", "a\uFFFD", std::nullopt);	// BOMがあれば、誤りがあってもUTF-8
	CheckBroken("\x80日\xFF", "\uFFFD日\uFFFD", Encoding::Utf8);
	CheckBroken("\xC0\x80", "\uFFFD\uFFFD", Encoding::Utf8);				// 余分に長い書き方
	CheckBroken("\xE0\x9F\xBF", "\uFFFD\uFFFD\uFFFD", Encoding::Utf8);
	CheckBroken("\xF0\x8F\xBF\xBF", "\uFFFD\uFFFD\uFFFD\uFFFD", Encoding::Utf8);
	CheckBroken("\xED\xA0\x80", "\uFFFD\uFFFD\uFFFD", Encoding::Utf8);		// サロゲート
	CheckBroken("\xF4\x90\x80\x80", "\uFFFD\uFFFD\uFFFD\uFFFD", Encoding::Utf8);	// U+110000
	CheckBroken("\xE3\x81あ", "\uFFFDあ", Encoding::Utf8);				// 次の文字は巻き込まない
}

TEST_CASE("UTF-16の、サロゲートの片割れと、余った1バイト") {
	CheckBroken("\xFF\xFE\x42\xD8"s, "\uFFFD", std::nullopt);
	CheckBroken("\xFF\xFE\x42\xD8\x41\0"s, "\uFFFDA", std::nullopt);
	CheckBroken("\xFF\xFE\xB7\xDF\x42\xD8"s, "\uFFFD\uFFFD", std::nullopt);
	CheckBroken("\xFE\xFF\xD8\x42\xD8\x42\xDF\xB7"s, "\uFFFD𠮷", std::nullopt);
	CheckBroken("\xFF\xFE\x41\0\x42"s, "A\uFFFD", std::nullopt);
	CheckBroken("\x41"s, "\uFFFD", Encoding::Utf16Le);
}

TEST_CASE("Unicodeのすべての文字が、UTF-8とUTF-16で往復する") {
	std::string text;
	for (char32_t code = 0; code < 0x110000; code++) {
		if (code == 0xD800) {
			code = 0xE000;
		}
		std::string bytes;	// UTF-32から作ったUTF-16
		if (code < 0x10000) {
			bytes = { static_cast<char>(code >> 8), static_cast<char>(code) };
		} else {
			const char32_t high = 0xD800 + ((code - 0x10000) >> 10), low = 0xDC00 + (code & 0x3FF);
			bytes = { static_cast<char>(high >> 8), static_cast<char>(high), static_cast<char>(low >> 8), static_cast<char>(low) };
		}
		text += bytes;
	}
	for (const Encoding encoding : { Encoding::Utf16Be, Encoding::Utf16Le }) {
		const codec::Decoded decoded = Decode(text, encoding);
		REQUIRE(decoded.text.size() == 0x80 + 0x780 * 2 + 0xF000 * 3 + 0x100000 * 4);
		const codec::Decoded again = Decode(decoded.text);
		CHECK(again.exact);
		CHECK(again.format.encoding == Encoding::Utf8);
		CHECK((Encode(decoded.text, encoding).bytes == text));
		for (size_t i = 0; i < text.size(); i += 2) {
			std::swap(text[i], text[i + 1]);
		}
	}
}

TEST_CASE("Shift_JISで表せない文字は、数と最初の場所を知らせ、何も書かない") {
	CheckMissing(Encode("é", Encoding::ShiftJis), 1, 0);
	CheckMissing(Encode("〜〜あ𠮷い¥\r\né", Encoding::ShiftJis), 3, 9);
	// 似た文字に、黙って置き換えない
	for (const char *text : { "¥", "‾", "ö", "©", "«", "µ", "¦", "–", "™", "\uFFFD", "\u200B", "か\u3099" }) {
		CAPTURE(text);
		CHECK(Encode(text, Encoding::ShiftJis).missing == 1);
	}
	// 正しいUTF-8でない所も、黙って置き換えない
	CheckMissing(Encode("あ\xE3\x81い\xFF", Encoding::ShiftJis), 2, 3);
	CheckMissing(Encode("あ\xE3\x81い\xFF", Encoding::Utf16Le, true), 2, 3);
}

TEST_CASE("Shift_JISにある、見た目が同じ文字には置き換える") {
	const struct {
		const char *from, *bytes, *to;
	} table[] = {
		{ "\u301C", "\x81\x60", "\uFF5E" },
		{ "\u2212", "\x81\x7C", "\uFF0D" },
		{ "\u2016", "\x81\x61", "\u2225" },
		{ "\u2014", "\x81\x5C", "\u2015" },
		{ "\u00A2", "\x81\x91", "\uFFE0" },
		{ "\u00A3", "\x81\x92", "\uFFE1" },
		{ "\u00AC", "\x81\xCA", "\uFFE2" },
		{ "\u00A0", " ", " " },
	};
	for (const auto &[from, bytes, to] : table) {
		CAPTURE(from);
		CHECK(Encode(from, Encoding::ShiftJis).bytes == bytes);
		CHECK(Encode(to, Encoding::ShiftJis).bytes == bytes);
		// Shift_JISから読むと置き換えた後の文字になり、保存しても変わらない
		CheckSame("\x82\xA0"s + bytes, "あ"s + to, { Encoding::ShiftJis, false, Eol::CrLf });
		// ほかの文字コードでは置き換えない
		CheckSame(from, from, { Encoding::Utf8, false, Eol::CrLf });
		const codec::Encoded wide = Encode(from, Encoding::Utf16Le, true);
		CHECK(Decode(wide.bytes).text == from);
	}
}

TEST_CASE("Shift_JISで読めるすべての文字が、保存しても変わらない") {
	std::map<std::string, std::string> codes;	// 文字と、最初に見つけた番号
	int pairs = 0, moved = 0;
	for (int code = 0; code < 0x10000; code++) {
		if (code == 0x100) {
			code = 0x8100;	// 2バイトの番号
		}
		std::string bytes(1, static_cast<char>(code));
		if (code > 0xFF) {
			bytes.insert(0, 1, static_cast<char>(code >> 8));
		}
		const codec::Decoded decoded = Decode(bytes, Encoding::ShiftJis);
		// 1バイトの文字が2つ並んだだけのものは除く
		const codec::Decoded head = Decode(bytes.substr(0, 1), Encoding::ShiftJis);
		if (!decoded.exact || (code > 0xFF && head.exact)) {
			continue;
		}
		CAPTURE(code);
		pairs += code > 0xFF;
		const codec::Encoded encoded = Encode(decoded.text, Encoding::ShiftJis);
		CHECK(encoded.missing == 0);
		// 番号が2つある文字は、もう一方の番号になることがある
		const bool twice = !codes.emplace(decoded.text, bytes).second;
		moved += encoded.bytes != bytes;
		CHECK(Decode(encoded.bytes, Encoding::ShiftJis).text == decoded.text);
		CHECK_FALSE((twice && decoded.text == "・"));	// 決まりにない番号を「・」として通していない
	}
	CHECK(pairs == 9604);	// 記号、かな、漢字7724と、外字1880
	CHECK(moved == 398);
}

TEST_CASE("どんなバイト列でも、戻せると言ったら、保存しても変わらない") {
	const std::string parts[] = {
		"a", "\r", "\n", "\0"s, "日", "é", "\u301C", "\u00A0", "𠮷", "\x82\xA0", "\x81\x60", "\x81\x5C", "\xB1",
		"\xEF\xBB\xBF", "\xFF\xFE", "\xFE\xFF", "\xE3\x81", "\xF0\x9F", "\x42\xD8", "\xB7\xDF", "\x80", "\xA0", "\xFD",
	};
	std::mt19937 random(1);
	int exact = 0;
	for (int i = 0; i < 100'000; i++) {
		std::string bytes;
		for (unsigned left = random() % 6; left > 0; left--) {
			bytes += parts[random() % std::size(parts)];
		}
		std::optional<Encoding> chosen;
		if (const unsigned pick = random() % 5; pick < 4) {
			chosen = static_cast<Encoding>(pick);
		}
		const codec::Decoded decoded = Decode(bytes, chosen);
		if (!Decode(decoded.text, Encoding::Utf8).exact) {
			FAIL("本文が、正しいUTF-8でない");
		}
		if (!decoded.exact) {
			continue;
		}
		exact++;
		const codec::Encoded encoded = codec::Encode(decoded.text, decoded.format, cp932);
		const bool same = decoded.format.encoding == Encoding::ShiftJis
			? Decode(encoded.bytes, Encoding::ShiftJis).text == decoded.text	// 番号が2つある文字は、バイトが変わってよい
			: encoded.bytes == bytes;
		if (encoded.missing != 0 || !same) {
			FAIL("保存すると変わる");
		}
	}
	CHECK(exact > 10'000);
}

TEST_CASE("改行をそろえる") {
	const std::string mixed = "\r\na\nb\rc\r\r\n\n\rd";
	CHECK(codec::WithEol(mixed, Eol::CrLf) == "\r\na\r\nb\r\nc\r\n\r\n\r\n\r\nd");
	CHECK(codec::WithEol(mixed, Eol::Lf) == "\na\nb\nc\n\n\n\nd");
	CHECK(codec::WithEol(mixed, Eol::Cr) == "\ra\rb\rc\r\r\r\rd");
	CHECK(codec::WithEol("", Eol::Lf).empty());
	CHECK(codec::WithEol("あ\r", Eol::Lf) == "あ\n");
}

TEST_CASE("桁は、半角が1、全角が2、タブは次のタブ位置まで") {
	CHECK(codec::Column("", 4) == 1);
	CHECK(codec::Column("abc", 4) == 4);
	CHECK(codec::Column("\t", 4) == 5);
	CHECK(codec::Column("abc\t", 4) == 5);
	CHECK(codec::Column("abcd\t", 4) == 9);
	CHECK(codec::Column("あ\t", 4) == 5);
	CHECK(codec::Column("あい\tう", 4) == 11);
	CHECK(codec::Column("abc\t", 8) == 9);
	for (const char *half : { "~", "ｱ", "ﾞ", "é", "¥", "•", "–", "—", "≤", "€", "\uFFFD", "\xE3" }) {
		CAPTURE(half);
		CHECK(codec::Column(half, 4) == 2);
	}
	for (const char *full : { "漢", "　", "、", "Ａ", "～", "￥", "α", "Я", "①", "→", "○", "─", "…", "“", "×", "※", "🙂", "𠮷", "한", "\uE000" }) {
		CAPTURE(full);
		CHECK(codec::Column(full, 4) == 3);
	}
}

TEST_CASE("画面に出す名前") {
	const auto name = [](Encoding encoding, bool bom) { return std::wstring(codec::EncodingName({ encoding, bom, Eol::CrLf })); };
	CHECK((name(Encoding::Utf8, false) == L"UTF-8"));
	CHECK((name(Encoding::Utf8, true) == L"UTF-8（BOMあり）"));
	CHECK((name(Encoding::Utf16Le, true) == L"UTF-16"));
	CHECK((name(Encoding::Utf16Le, false) == L"UTF-16（BOMなし）"));
	CHECK((name(Encoding::Utf16Be, true) == L"UTF-16BE"));
	CHECK((name(Encoding::Utf16Be, false) == L"UTF-16BE（BOMなし）"));
	CHECK((name(Encoding::ShiftJis, false) == L"Shift_JIS"));
	CHECK((std::wstring(codec::EolName(Eol::CrLf)) == L"CRLF"));
	CHECK((std::wstring(codec::EolName(Eol::Lf)) == L"LF"));
	CHECK((std::wstring(codec::EolName(Eol::Cr)) == L"CR"));
}

TEST_CASE("10MBでも、開くのを待たせない") {
	const auto milliseconds = [](const auto &action) {
		const auto start = std::chrono::steady_clock::now();
		action();
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	};
	std::string text;
	while (text.size() < 10'000'000) {
		text += "2026-12-25 10:00:00 INFO 画面共有に映らないテキストエディター、原稿にも使える。\r\n";
	}
	const std::string shiftJis = Encode(text, Encoding::ShiftJis).bytes;
	const std::string utf16 = Encode(text, Encoding::Utf16Le, true).bytes;
	const std::string nearly = text + "\xFF";	// 最後だけ誤り。どの文字コードでもない
	const std::pair<const char *, const std::string &> files[] = {
		{ "UTF-8", text }, { "UTF-16", utf16 }, { "Shift_JIS", shiftJis }, { "判別できない", nearly },
	};
	for (const auto &[name, bytes] : files) {
		codec::Decoded decoded;
		codec::Encoded encoded;
		const double open = milliseconds([&] { decoded = Decode(bytes); });
		const double save = milliseconds([&] { encoded = codec::Encode(decoded.text, decoded.format, cp932); });
		std::printf("10MBの%s：開く %.0f ms、保存する %.0f ms\n", name, open, save);
		CHECK(open < 500);
		CHECK((!decoded.exact || encoded.bytes == bytes));
	}
}
