#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

// 文字コードの判別と変換、改行コード、桁の計算。画面にもOSにも依存しない。
// 本文はUTF-8で持ち、位置は先頭からのバイト数で表す
namespace codec {

enum class Encoding { Utf8, Utf16Le, Utf16Be, ShiftJis };
enum class Eol { CrLf, Lf, Cr };

// ファイルの書き方。最初の値は、新規のときのもの
struct Format {
	Encoding encoding = Encoding::Utf8;
	bool bom = false;		// Shift_JISでは使わない
	Eol eol = Eol::CrLf;	// 混ざっているときは、いちばん多いもの。同数なら CrLf、Lf の順に選ぶ。なければ CrLf
	bool operator==(const Format &) const = default;
};

// 画面に出す名前。普通の書き方には印を付けない。
// 「UTF-8」「UTF-8（BOMあり）」「UTF-16」「UTF-16（BOMなし）」「UTF-16BE」「UTF-16BE（BOMなし）」「Shift_JIS」
const wchar_t *EncodingName(const Format &format);
// 「CRLF」「LF」「CR」
const wchar_t *EolName(Eol eol);

// Shift_JIS（コードページ932）との変換。OSの機能を使うので、外から渡す
struct Cp932 {
	// strict なら、誤りがあると false。strict でなければ、誤りを別の文字に置き換えて最後まで読む
	bool (*toUtf16)(std::string_view bytes, bool strict, std::u16string &out);
	// 1文字でも表せなければ false。似た文字に置き換えてはならない
	bool (*fromUtf16)(std::u16string_view text, std::string &out);
};

struct Decoded {
	std::string text;		// 必ず正しいUTF-8。BOMは含まない。改行は元のまま
	Format format;
	bool exact = true;		// false なら、元の内容に戻せない。書き込んではならない
};
// chosen が空なら判別する。あれば、その文字コードで読む。
// BOMのないUTF-16らしいものは、読み方を選ぶまで exact を false にする。
// UTF-16は、どちらを選んでもBOMに従い、BOMがなければ選んだ方で読む
Decoded Decode(std::string bytes, std::optional<Encoding> chosen, const Cp932 &cp932);

struct Encoded {
	std::string bytes;		// 表せない文字があれば空
	int missing = 0;		// 表せない文字の数
	size_t first = 0;		// その最初の位置。text の先頭からのバイト数
};
// format.eol は見ない。改行は text にあるとおりに書く。
// Shift_JISでは、「〜」のように見た目が同じ文字があるものだけ、それに置き換える。ほかの置き換えはせず、missing に数える
Encoded Encode(std::string_view text, const Format &format, const Cp932 &cp932);

// 改行をすべて eol にそろえる
std::string WithEol(std::string_view text, Eol eol);

// 1から数えた桁。before は、行の先頭からその位置まで。半角は1、全角は2、タブは次のタブ位置まで
int Column(std::string_view before, int tabWidth);

}
