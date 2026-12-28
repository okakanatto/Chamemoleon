// ビルド例（Linux）：g++ -std=c++20 -O2 -Isrc tests/replace_rules_test.cpp -lpcre2-8 -o t && ./t
#include "core/ReplaceRules.hpp"
#include <cstdio>

static int failed = 0;

static std::string WithLineEnd(std::string_view text, bool crlf) {
	std::string out;
	for (const char c : text) {
		if (c == '\n' && crlf) {
			out += '\r';
		}
		out += c;
	}
	return out;
}

static void Expect(bool ok, const char *name, const std::string &got) {
	if (!ok) {
		failed++;
	}
	std::printf("%s %s%s%s\n", ok ? "OK" : "NG", name, ok ? "" : " → ", ok ? "" : got.c_str());
}

struct Case { const char *name, *source, *pattern, *replacement, *want; int count; };

// 本文と期待は \n で書く。CRLFとLFの両方で試す
static const Case cases[] = {
	{ "空行を消す", "あ\n\nい\n\n\nう\n", R"(^\r\n)", "", "あ\nい\nう\n", 3 },
	{ "空行を消す（\\nで書く）", "あ\n\nい\n", R"(^\n)", "", "あ\nい\n", 1 },
	{ "行をつなぐ", "あ\nい\nう", R"(\r\n)", ",", "あ,い,う", 2 },
	{ "行をつなぐ（\\nで書く）", "あ\nい\nう", R"(\n)", ",", "あ,い,う", 2 },
	{ "カンマで改行する", "a,b\n", ",", R"(\r\n)", "a\nb\n", 1 },
	{ "カンマで改行する（\\nで書く）", "a,b\n", ",", R"(\n)", "a\nb\n", 1 },
	{ "日付の形を変える", "2026/12/25\n", R"((\d{4})/(\d\d)/(\d\d))", "$1-$2-$3", "2026-12-25\n", 1 },
	{ "行頭に付ける", "あ\nい\n", "^", "・", "・あ\n・い\n", 2 },
	{ "行末に付ける", "あ\nい\n", "$", "。", "あ。\nい。\n", 2 },
	{ "行末の空白を消す（改行は残る）", "あ  \nい\t\n\nう", R"(\s+$)", "", "あ\nい\n\nう", 2 },
	{ "1列目を消す（次の行へはみ出さない）", "a,b\nなし\nc,d\n", "^[^,]*,", "", "b\nなし\nd\n", 2 },
	{ "続く空行を1つにする", "あ\n\n\n\nい", R"(\n{3,})", R"(\n\n)", "あ\n\nい", 1 },
	{ "行をまたいで一致する", "開始\n中\n終了\n", R"(開始\n.*\n終了)", "X", "X\n", 1 },
	{ "改行の集まり", "あ\n\nい", R"([\r\n]+)", "|", "あ|い", 1 },
	{ "引用符で囲む", "a,b\nc,d", "[^,]+", R"("$0")", "\"a\",\"b\"\n\"c\",\"d\"", 4 },
	{ "パスを入れても壊れない", "x\n", "x", R"(C:\Users\Desktop)", "C:\\Users\\Desktop\n", 1 },
	{ "\\1 も使える", "ab\n", "(a)(b)", R"(\2\1)", "ba\n", 1 },
	{ "$$ は $", "x\n", "x", "$$100", "$100\n", 1 },
	{ "末尾の $ はそのまま", "x\n", "x", "100$", "100$\n", 1 },
	{ "${1} の後ろに数字を続ける", "a\n", "(a)", "${1}0", "a0\n", 1 },
	{ "長さ0の一致で止まらない", "ab\n", "x*", "-", "-a-b-\n", 3 },
	{ "絵文字を分割しない", "😀あ\n", "(.)(.)", "$2$1", "あ😀\n", 1 },
	{ "全角の数字も \\d", "１２3\n", R"(\d+)", "N", "N\n", 1 },
};

int main() {
	for (const bool crlf : { true, false }) {
		std::printf("--- %s\n", crlf ? "CRLF" : "LF");
		for (const Case &c : cases) {
			const rules::Result r = rules::ReplaceAll(WithLineEnd(c.source, crlf), c.pattern, c.replacement);
			Expect(r.error.empty() && r.text == WithLineEnd(c.want, crlf) && r.count == c.count, c.name, r.error + r.text + " (" + std::to_string(r.count) + "件)");
		}
	}
	std::printf("--- 誤りの文言\n");
	const Case errors[] = {
		{ "", "a", "(a", "", "( が閉じられていません", 0 }, { "", "a", "a)", "", ") に対応する ( がありません", 0 },
		{ "", "a", "[a", "", "[ が閉じられていません", 0 }, { "", "a", "*", "", "* + ? の前に文字がありません", 0 },
		{ "", "a", "a\\", "", "\\ で終わっています", 0 }, { "", "a", "[z-a]", "", "[ ] の中の範囲が逆です", 0 },
		{ "", "a", "a{3,1}", "", "{ } の中の大小が逆です", 0 }, { "", "a", "(a)\\2", "", "番号に当たる ( ) がありません", 0 },
		{ "", "a", "a", "$1", "$1 に当たる ( ) がありません", 0 },
		{ "", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab", "(a+)+$", "", "式が重すぎるため止めました", 0 },
	};
	for (const Case &c : errors) {
		const rules::Result r = rules::ReplaceAll(c.source, c.pattern, c.replacement);
		Expect(r.error == c.want, c.pattern, r.error);
	}
	std::printf("失敗 %d件\n", failed);
	return failed != 0;
}
