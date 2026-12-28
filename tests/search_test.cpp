#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#define DOCTEST_CONFIG_TREAT_CHAR_STAR_AS_STRING
#include <doctest/doctest.h>

#include "core/ReplaceRules.hpp"
#include "core/Search.hpp"
#include "core/TextCodec.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// 規則のテストにある例（cases）を、そのまま使う
#define main RulesTest
#include "replace_rules_test.cpp"
#undef main

using codec::Eol;
using search::Clock;
using search::Match;
using Step = search::Walker::Step;
using namespace std::chrono_literals;
using namespace std::string_literals;

namespace {

constexpr size_t npos = std::string::npos;

struct Conditions {
	bool matchCase = true;
	bool word = false;
};

// 組み立てた式と、要るなら写し
struct Pattern {
	search::Regex regex;
	std::optional<search::Flat> flat;

	Pattern(std::string_view text, std::string_view body, Conditions conditions = {}) : regex(text, conditions.matchCase, conditions.word) {
		if (regex.AcrossLines()) {
			flat.emplace(body);
		}
	}
	std::unique_ptr<search::Walker> Walk(Match range) const {
		return std::make_unique<search::RegexWalker>(regex, flat ? &*flat : nullptr, range);
	}
};

// 一致をすべて集める。重すぎて止まってもよいときは last を渡し、終わり方を受け取る
std::vector<Match> Collect(search::Walker &walker, std::string_view body, Step *last = nullptr) {
	std::vector<Match> found;
	Match match;
	Step step;
	while ((step = walker.Next(body, match, Clock::now() + 1min)) == Step::Found) {
		found.push_back(match);
	}
	CHECK((step == Step::End || (last && step == Step::Failed)));
	CHECK(walker.Next(body, match, Clock::now() + 1min) == step);	// もう一度呼んでも変わらない
	if (last) {
		*last = step;
	}
	return found;
}

// 「1-3 5-5」の形にする
std::string Show(const std::vector<Match> &matches) {
	std::string out;
	for (const Match &match : matches) {
		out += (out.empty() ? "" : " ") + (match.start == npos ? "なし" : std::to_string(match.start) + "-" + std::to_string(match.end));
	}
	return out;
}

std::string Find(std::string_view body, std::string_view text, Conditions conditions = {}, std::optional<Match> range = std::nullopt) {
	const Pattern pattern(text, body, conditions);
	REQUIRE(pattern.regex.Error() == "");
	return Show(Collect(*pattern.Walk(range.value_or(Match{ 0, body.size() })), body));
}

struct Outcome {
	std::string text;	// 置き換えた後の本文
	int count = 0;
	std::string error;
};

std::string Applied(std::string_view body, const search::Replaced &replaced) {
	return std::string(body.substr(0, replaced.range.start)) + replaced.text + std::string(body.substr(replaced.range.end));
}

Outcome Replace(std::string_view body, std::string_view text, std::string_view with, std::string_view eol, Conditions conditions = {}) {
	const Pattern pattern(text, body, conditions);
	if (!pattern.regex.Error().empty()) {
		return { "", 0, pattern.regex.Error() };
	}
	const search::Replacement replacement(with, pattern.regex, eol);
	if (!replacement.Error().empty()) {
		return { "", 0, replacement.Error() };
	}
	std::vector<size_t> positions;
	const search::Replaced replaced = search::ReplaceAll(body, { { 0, body.size() } }, [&](Match range) { return pattern.Walk(range); }, replacement, positions, Clock::now() + 1min);
	if (!replaced.error.empty()) {
		return { "", 0, replaced.error };
	}
	return { Applied(body, replaced), replaced.count, "" };
}

std::string Lf(std::string_view text) {
	return codec::WithEol(text, Eol::Lf);
}

// 改行を、CRLF、LF、CRの順に入れ替える
std::string Mixed(std::string_view lf) {
	std::string out;
	size_t lines = 0;
	for (const char c : lf) {
		if (c == '\n') {
			out += lines % 3 == 0 ? "\r\n" : lines % 3 == 1 ? "\n" : "\r";
			lines++;
		} else {
			out += c;
		}
	}
	return out;
}

// 同じ本文を、改行の種類を変えて試す
const struct Kind {
	const char *name;
	std::string (*convert)(std::string_view lf);
	const char *eol;
} kinds[] = {
	{ "CRLF", [](std::string_view lf) { return codec::WithEol(lf, Eol::CrLf); }, "\r\n" },
	{ "LF", [](std::string_view lf) { return std::string(lf); }, "\n" },
	{ "CR", [](std::string_view lf) { return codec::WithEol(lf, Eol::Cr); }, "\r" },
	{ "混在", Mixed, "\r\n" },
};

// 乱数で式と本文を作る。どの環境でも同じものになるよう、標準の分布は使わない
class Random {
public:
	size_t Below(size_t count) { return engine() % count; }
	template <size_t count> const char *Pick(const char *const (&list)[count]) { return list[Below(count)]; }

	// 日本語、絵文字、空行、行頭と行末の空白が、ほどよく出る短い本文。改行はLF
	std::string Body() {
		static const char *const parts[] = { "a", "a", "a", "b", "b", "A", "1", "１", ",", " ", " ", "\t", "あ", "あ", "い", "ア", "😀", "é", "\n", "\n", "\n", "\n", "\n\n" };
		std::string body;
		for (size_t left = Below(25); left > 0; left--) {
			body += Pick(parts);
		}
		return body;
	}

	// around が false なら、前の文字で結果が変わる書き方を使わない
	std::string Expression(bool around, int depth = 2) {
		static const char *const atoms[] = { "a", "a", "b", "あ", "い", "😀", ",", ".", ".", "\\w", "\\W", "\\s", "\\S", "\\d", "\\t", "[^a]", "[ab]", "[^,]", "[あ-ん]", "$", "$", "(?=b)", "(?!a)", "(?i)", "(?s)", "\\K" };
		static const char *const breaks[] = { "\\n", "\\r\\n", "\\r", "\\R", "[\\r\\n]", "[^\\n]" };
		static const char *const arounds[] = { "^", "^", "^", "\\b", "\\B", "(?<=a)", "(?<!あ)", "(?<=\\n)", "\\A", "\\G" };
		static const char *const repeats[] = { "", "", "", "", "", "*", "+", "?", "{2}", "{0,2}", "*?", "+?", "?+" };
		std::string out;
		for (size_t left = 1 + Below(3); left > 0; left--) {
			const size_t kind = Below(20);
			if (kind < 3 && depth > 0) {
				out += (kind == 0 ? "(?:" : "(") + Expression(around, depth - 1) + ")";
			} else if (kind == 3 && depth > 0) {
				out += "(?:" + Expression(around, depth - 1) + "|" + Expression(around, depth - 1) + ")";
			} else if (kind < 7) {
				out += Pick(breaks);
			} else if (kind < 9 && around) {
				out += Pick(arounds);
			} else {
				out += Pick(atoms);
			}
			out += Pick(repeats);
		}
		return Below(8) == 0 ? out + "|" + Pick(atoms) : out;
	}

	std::string With() {
		static const char *const list[] = { "", "x", "・", "$0", "[$0]", "$1", "<$1>$2", "\\n", "$0\\r\\n", "\\t$$\\q", "${1}0" };
		return Pick(list);
	}

private:
	std::mt19937 engine{ 1 };
};

// 文字の境目だけを並べる
std::vector<size_t> Boundaries(std::string_view body) {
	std::vector<size_t> out;
	for (size_t i = 0; i <= body.size(); i++) {
		if (i == body.size() || (static_cast<unsigned char>(body[i]) & 0xC0) != 0x80) {
			out.push_back(i);
		}
	}
	return out;
}

bool InCrLf(std::string_view body, size_t position) {
	return position > 0 && position < body.size() && body[position - 1] == '\r' && body[position] == '\n';
}

// 48バイトの行が並ぶ、10MBのログ
std::string BigLog(std::string_view eol) {
	std::string body;
	char line[64];
	for (int i = 0; body.size() < 10'000'000; i++) {
		std::snprintf(line, sizeof line, "2026-12-25 %02d:%02d:%02d info id=%07d 処理完了", i / 3600 % 24, i / 60 % 60, i % 60, i);
		body.append(line).append(eol);
	}
	return body;
}

// 1行だけの、10MBのJSON
std::string BigLine() {
	std::string body = "[";
	for (int i = 0; body.size() < 10'000'000; i++) {
		body += "{\"id\":" + std::to_string(1'000'000 + i) + ",\"name\":\"項目\",\"tags\":[1,2,3]},";
	}
	return body;
}

double Milliseconds(Clock::time_point start) {
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

}

TEST_CASE("規則のテストの例が、どの改行でも通る") {
	for (const Kind &kind : kinds) {
		CAPTURE(kind.name);
		for (const Case &c : cases) {
			CAPTURE(c.name);
			const Outcome got = Replace(kind.convert(c.source), c.pattern, c.replacement, kind.eol);
			CHECK(got.error == "");
			CHECK(got.count == c.count);
			if (kind.convert == Mixed) {
				CHECK(Lf(got.text) == c.want);	// 触っていない改行は、元のまま残る
			} else {
				CHECK(got.text == kind.convert(c.want));
			}
		}
	}
}

TEST_CASE("触っていない改行と、一致の中の改行は、元のまま残る") {
	const std::string body = "a,b\nc\r\nd\re";
	CHECK(Replace(body, ",", "\\n", "\r\n").text == "a\r\nb\nc\r\nd\re");
	CHECK(Replace(body, "\\n", "|", "\r\n").text == "a,b|c|d|e");
	CHECK(Replace(body, "(\\w\\n)", "$1$1", "\r\n").text == "a,b\nb\nc\r\nc\r\nd\rd\re");
	CHECK(Replace(body, "$", ";", "\r\n").text == "a,b;\nc;\r\nd;\re;");
}

TEST_CASE("見つかる場所") {
	CHECK(Find("a,b\r\n\r\n,\n,\r,", ",") == "1-2 7-8 9-10 11-12");
	CHECK(Find("あa😀a", "a") == "3-4 8-9");
	CHECK(Find("a\r\n\r\nb\n\rc", "^$") == "3-3 7-7");
	CHECK(Find("ab\r\ncd\r\n", "$") == "2-2 6-6");	// 最後の改行の後ろは、行ではない
	CHECK(Find("ab\r\ncd\r\n", "\\R") == "2-4 6-8");
	CHECK(Find("a\r\n\nb\r", "\\n+") == "1-4 5-6");
	CHECK(Find("a\n\r\n\rb", "a[\\r\\n]+b") == "0-6");
	CHECK(Find("ab\ncd", "[^,]+") == "0-2 3-5");	// 次の行へはみ出さない
	CHECK(Find("", "^") == "");
	CHECK(Find("\n", "^") == "0-0");
	CHECK(Find("xaxx", "x*") == "0-1 1-1 2-4 4-4");
	CHECK(Find("f(a(b)c) (", "\\((?:[^()]|(?R))*\\)") == "1-8");
}

TEST_CASE("大文字小文字と、単語") {
	CHECK(Find("Ab aB", "ab", { true, false }) == "");
	CHECK(Find("Ab aB", "ab", { false, false }) == "0-2 3-5");
	CHECK(Find("É é", "é", { false, false }) == "0-2 3-5");
	CHECK(Find("cat category bobcat dog", "cat|dog", { true, true }) == "0-3 20-23");
	CHECK(Find("猫 猫舌 子猫", "猫", { true, true }) == "0-3");
	CHECK(Find("cat\r\n cat\r\ndog", "cat\\n", { true, true }) == "6-11");	// 改行の後ろも、単語の端でなければならない
	CHECK(Find("a\r\nb", "\\n", { true, true }) == "1-3");
	// 囲むと意味が変わる書き方
	CHECK(Find("cat cats", "(?x) cat # ねこ", { true, true }) == "0-3");
	CHECK(Find("a.b a.bc", "\\Qa.b", { true, true }) == "0-3");
	CHECK(Find("a.b axb", "\\Qa.b") == "0-3");
	CHECK(Find("aab", "\\Ga") == "0-1 1-2");
}

TEST_CASE("改行をまたぐ式を見分ける") {
	const struct {
		const char *pattern;
		bool acrossLines;
	} table[] = { { "\\n", true }, { "a\\r\\nb", true }, { "\\R", true }, { "[^\\r\\n]", true }, { "\\\\n", false }, { "^a$", false }, { "\\s+$", false } };
	for (const auto &[pattern, acrossLines] : table) {
		CAPTURE(pattern);
		CHECK(search::Regex(pattern, true, false).AcrossLines() == acrossLines);
	}
}

TEST_CASE("( ) に当たる所") {
	const auto groups = [](std::string_view body, std::string_view text) {
		const Pattern pattern(text, body);
		const auto walker = pattern.Walk({ 0, body.size() });
		std::string out;
		Match match;
		while (walker->Next(body, match, Clock::now() + 1min) == Step::Found) {
			CHECK(walker->Groups().size() == static_cast<size_t>(pattern.regex.GroupCount()) + 1);
			CHECK(walker->Groups()[0] == match);
			out += "[" + Show(walker->Groups()) + "]";
		}
		return out;
	};
	CHECK(groups("ab\r\nab", "(a)(x)?(b)") == "[0-2 0-1 なし 1-2][4-6 4-5 なし 5-6]");
	CHECK(groups("ab", "(a)(x)?") == "[0-1 0-1 なし]");	// 後ろの当たらなかったもの
	CHECK(groups("ab", "a(?=(b))") == "[0-1 1-2]");		// 一致の外にある
	CHECK(groups("\r\na\r\nb", "(\\w)(\\n)(\\w)") == "[2-6 2-3 3-5 5-6]");
	CHECK(groups("ab", "(?<x>a)|b") == "[0-1 0-1][1-2 なし]");
}

TEST_CASE("写しとの、位置の対応") {
	Random random;
	for (int i = 0; i < 2000; i++) {
		std::string body = random.Body();
		for (char &c : body) {
			if (c == '\n' && random.Below(2) == 0) {
				c = '\r';	// 「\r\n」「\n\r」「\r\r\n」なども混ざる
			}
		}
		CAPTURE(body);
		const search::Flat flat(body);
		REQUIRE(std::string(flat.Text()) == Lf(body));
		size_t position = 0;	// 写しでの位置
		for (size_t at = 0; at <= body.size(); at++) {
			if (InCrLf(body, at)) {
				REQUIRE(flat.FromBody(at) == position - 1);
				continue;
			}
			REQUIRE(flat.FromBody(at) == position);
			REQUIRE(flat.ToBody(position) == at);
			position++;
		}
	}
}

TEST_CASE("乱数で作った式の結果が、規則と同じ") {
	Random random;
	int errors = 0, same = 0, replaced = 0;
	for (int i = 0; i < 40'000; i++) {
		// 前後に | を付けるのは、間の文字を消して、CRとLFが1つの改行になるのを避けるため
		const std::string lf = random.Body(), text = random.Expression(true), with = "|"s + random.With() + "|";
		const Conditions conditions = { random.Below(2) == 0, random.Below(4) == 0 };
		CAPTURE(lf);
		CAPTURE(text);
		CAPTURE(with);
		CAPTURE(conditions.matchCase);
		CAPTURE(conditions.word);
		const rules::Result plain = rules::ReplaceAll("", text, with, !conditions.matchCase);
		if (!plain.error.empty()) {
			REQUIRE(Replace(lf, text, with, "\n", conditions).error == plain.error);
			errors++;
			continue;
		}
		const std::string rule = conditions.word ? "\\b(?:" + text + ")\\b" : text;
		const rules::Result want = rules::ReplaceAll(lf, rule, with, !conditions.matchCase);
		const std::string result = Lf(want.text);	// 改行のない本文では、CRLFが入っている
		for (const Kind &kind : kinds) {
			CAPTURE(kind.name);
			const std::string body = kind.convert(lf);
			const Outcome got = Replace(body, text, with, kind.eol, conditions);
			REQUIRE(got.error == want.error);
			REQUIRE(got.count == want.count);
			REQUIRE(Lf(got.text) == result);
			if (kind.convert != Mixed && want.error.empty()) {
				REQUIRE(got.text == kind.convert(result));
			}
		}
		same++;
		replaced += want.count > 0;
	}
	std::printf("乱数の式：比べた %d、置き換わった %d、誤り %d\n", same, replaced, errors);
	CHECK(replaced > 10'000);
}

TEST_CASE("空白で始まる式は、どの種類の空白にも、規則と同じに一致する") {
	const char *const spaces[] = { "\t", "\v", "\f", " ", "\xC2\x85", "\xC2\xA0", "\xE1\x9A\x80", "\xE1\xA0\x8E", "\xE2\x80\x80", "\xE2\x80\x8A", "\xE2\x80\xA8", "\xE2\x80\xA9", "\xE2\x80\xAF", "\xE2\x81\x9F", "　" };
	const char *const others[] = { "\xE2\x80\x8B", "\xEF\xBB\xBF" };	// 幅のない空白とBOMは、空白とみなさない
	const auto check = [](const std::string &space, bool matched) {
		CAPTURE(space);
		const std::string body = "a" + space + "b" + space + space + "\r\n" + space + "c";
		for (const char *const text : { "\\s", "\\s+$", "(\\s+)$", "((\\s)b)", "\\s*", "\\s\\r\\n\\s" }) {
			CAPTURE(text);
			const rules::Result want = rules::ReplaceAll(body, text, "[$0]", false);
			REQUIRE(want.error == "");
			const Outcome got = Replace(body, text, "[$0]", "\r\n");
			CHECK(got.text == want.text);
			CHECK(got.count == want.count);
			CHECK((std::string_view(text) == "\\s*" || (got.count > 0) == matched));
		}
	};
	for (const char *const space : spaces) {
		check(space, true);
	}
	for (const char *const other : others) {
		check(other, false);
	}
	CHECK(Replace("a \t", "(\\s)(\\s)$", "$2$1", "\r\n").text == "a\t ");		// ( ) の番号は変わらない
}

TEST_CASE("途中で止めて続けても、同じ結果になる") {
	Random random;
	size_t pauses = 0;
	for (int i = 0; i < 4000; i++) {
		const std::string body = Mixed(random.Body() + random.Body() + random.Body()), text = random.Expression(true);
		const Pattern pattern(text, body, { random.Below(2) == 0, random.Below(4) == 0 });
		if (!pattern.regex.Error().empty()) {
			continue;
		}
		CAPTURE(body);
		CAPTURE(text);
		Step last;
		const std::vector<Match> want = Collect(*pattern.Walk({ 0, body.size() }), body, &last);
		const auto walker = pattern.Walk({ 0, body.size() });
		std::vector<Match> got;
		std::string copy = body;
		Match match;
		Step step;
		auto slice = 0ns;	// 止まるたびに延ばし、遅い環境でも必ず進むようにする
		while ((step = walker->Next(copy, match, Clock::now() + slice)) == Step::Found || step == Step::Pause) {
			if (step == Step::Found) {
				got.push_back(match);
			} else {
				copy = std::string(body);	// 本文の場所は変わっていてよい
				slice += 20ns;
				pauses++;
			}
		}
		REQUIRE(step == last);
		REQUIRE(Show(got) == Show(want));
	}
	std::printf("止めた回数：%zu\n", pauses);
	CHECK(pauses > 4000);
}

TEST_CASE("1つの長い行でも、1回の照合の途中で止まる") {
	std::string body;
	for (int i = 0; i < 100'000; i++) {
		body += "ab ";
	}
	body += "ab!";
	for (const char *text : { "\\w+!", "\\w+!|\\n" }) {
		CAPTURE(text);
		const Pattern pattern(text, body);
		const auto walker = pattern.Walk({ 0, body.size() });
		int pauses = 0, found = 0;
		Match match;
		Step step;
		while ((step = walker->Next(body, match, Clock::now() + 200us)) != Step::End) {
			REQUIRE(step != Step::Failed);
			(step == Step::Found ? found : pauses)++;
		}
		CHECK(found == 1);
		CHECK(pauses > 1);	// 照合は2回しか呼ばない
	}
}

TEST_CASE("範囲に丸ごと収まるものだけを出す") {
	const std::string body = "abc abc\r\nabc\r\n";
	CHECK(Find(body, "abc", {}, Match{ 0, 7 }) == "0-3 4-7");
	CHECK(Find(body, "abc", {}, Match{ 1, 12 }) == "4-7 9-12");
	CHECK(Find(body, "abc", {}, Match{ 0, 6 }) == "0-3");
	CHECK(Find(body, "\\w+", {}, Match{ 1, 6 }) == "1-3");		// 6で終わる一致は、本文にはない
	CHECK(Find(body, "\\n", {}, Match{ 0, 8 }) == "");
	CHECK(Find(body, "\\n", {}, Match{ 8, 14 }) == "12-14");	// CRLFの間から始まる
	// 前後の文字は、範囲の外も見る
	CHECK(Find(body, "^", {}, Match{ 1, 14 }) == "9-9");
	CHECK(Find(body, "^|\\n", {}, Match{ 1, 14 }) == "7-9 9-9 12-14");
	CHECK(Find(body, "$", {}, Match{ 0, 5 }) == "");
	CHECK(Find(body, "(?<=a)b(?=c)", {}, Match{ 5, 6 }) == "5-6");
	CHECK(Find(body, "\\b", {}, Match{ 5, 7 }) == "7-7");
	// 行の先頭で終わる範囲は、その行を含まない
	CHECK(Find(body, "^", {}, Match{ 0, 9 }) == "0-0");
	CHECK(Find(body, "^|(?=\\n)", {}, Match{ 0, 9 }) == "0-0 7-7");
	CHECK(Find(body, "^", {}, Match{ 0, 10 }) == "0-0 9-9");
	CHECK(Find(body, "x*", {}, Match{ 9, 9 }) == "");
	CHECK(Find(body, "x*", {}, Match{ 0, 0 }) == "");
	CHECK(Find(body, "x*|\\n", {}, Match{ 0, 0 }) == "");
	CHECK(Find("あa", ".|\\n", {}, Match{ 1, 4 }) == "3-4");	// 文字の途中から始まる
}

TEST_CASE("乱数で作った範囲") {
	Random random;
	size_t found = 0, cut = 0;
	for (int i = 0; i < 40'000; i++) {
		const std::string body = Mixed(random.Body());
		const std::vector<size_t> places = Boundaries(body);
		Match range = { places[random.Below(places.size())], places[random.Below(places.size())] };
		if (range.end < range.start) {
			std::swap(range.start, range.end);
		}
		const bool fromHead = random.Below(2) == 0;
		if (fromHead) {
			range.start = 0;
		}
		// 途中から始まる範囲では、そこから後ろだけの本文と比べる
		const std::string text = random.Expression(fromHead);
		if (!search::Regex(text, true, false).Error().empty()) {
			continue;
		}
		CAPTURE(body);
		CAPTURE(text);
		CAPTURE(range.start);
		CAPTURE(range.end);
		const size_t start = range.start + InCrLf(body, range.start);
		const std::string rest = body.substr(start);
		const Pattern whole(text, rest);
		Step last;
		const std::vector<Match> matches = Collect(*whole.Walk({ 0, rest.size() }), rest, &last);
		if (last == Step::Failed) {
			continue;
		}
		const bool head = range.end < body.size() && (range.end == 0 || body[range.end - 1] == '\n' || (body[range.end - 1] == '\r' && body[range.end] != '\n'));
		std::vector<Match> want;
		for (const Match &match : matches) {
			const Match moved = { match.start + start, match.end + start };
			if (moved.end <= range.end && !(head && moved.start == range.end)) {
				want.push_back(moved);
			} else {
				cut++;
			}
		}
		const Pattern pattern(text, body);
		REQUIRE(Show(Collect(*pattern.Walk(range), body)) == Show(want));
		found += want.size();
	}
	std::printf("乱数の範囲：収まった %zu、はみ出した %zu\n", found, cut);
	CHECK(found > 10'000);
	CHECK(cut > 10'000);
}

TEST_CASE("式の誤りは、単語の指定があっても同じ文言") {
	const struct {
		const char *pattern, *error;
	} table[] = {
		{ "(a", "( が閉じられていません" }, { "a)", ") に対応する ( がありません" }, { "a)|(?:b", ") に対応する ( がありません" }, { "[a", "[ が閉じられていません" },
		{ "*", "* + ? の前に文字がありません" }, { "a\\", "\\ で終わっています" }, { "[z-a]", "[ ] の中の範囲が逆です" }, { "a{3,1}", "{ } の中の大小が逆です" },
		{ "(a)\\2", "番号に当たる ( ) がありません" }, { "\\y", "\\ の後に使えない文字があります" }, { "\\C", "式に誤りがあります" }, { "\xFF", "式に誤りがあります" },
	};
	for (const auto &[pattern, error] : table) {
		CAPTURE(pattern);
		for (const bool word : { false, true }) {
			CHECK(search::Regex(pattern, false, word).Error() == error);
		}
	}
	const search::Regex regex("(a)(b)", true, false);
	CHECK(regex.Error() == "");
	CHECK(regex.GroupCount() == 2);
	CHECK(search::Replacement("$2", regex, "\n").Error() == "");
	CHECK(search::Replacement("$3", regex, "\n").Error() == "$3 に当たる ( ) がありません");
}

TEST_CASE("置き換える文字列") {
	const std::string body = "ab\r\n";
	const auto append = [&](const search::Replacement &replacement) {
		std::string out = "<";
		replacement.Append(body, { { 0, 2 }, { 1, 2 }, { npos, npos } }, out);
		return out;
	};
	const search::Regex regex("a(b)(c)?", true, false);
	CHECK(append(search::Replacement("$1$2$0\\t$$\\\\\\q", regex, "\n")) == "<bab\t$\\\\q");
	CHECK(append(search::Replacement("\\r\\n|\\n|\\r", regex, "\r\n")) == "<\r\n|\r\n|\r\n");
	CHECK(append(search::Replacement("\\r\\n|\\n|\\r", regex, "\r")) == "<\r|\r|\r");
	CHECK(append(search::Replacement("", regex, "\n")) == "<");
	CHECK(append(search::Replacement("$1\\n")) == "<$1\\n");	// 正規表現でないときは、書いたとおり
	CHECK(append(search::Replacement("")) == "<");
}

TEST_CASE("すべて置き換えた結果と、位置の直し方") {
	const std::string body = "a,bb,,c\r\n,d";
	const auto replace = [&](std::string_view text, std::string_view with, const std::vector<Match> &ranges, std::vector<size_t> &positions) {
		const Pattern pattern(text, body);
		return search::ReplaceAll(body, ranges, [&](Match range) { return pattern.Walk(range); }, search::Replacement(with, pattern.regex, "\r\n"), positions, Clock::now() + 1min);
	};
	std::vector<size_t> positions = { 0, 1, 2, 4, 5, 6, 7, 9, 9, 10, 11 };
	search::Replaced replaced = replace(",", "--", { { 0, body.size() } }, positions);
	CHECK(replaced.count == 4);
	CHECK(replaced.range == Match{ 1, 10 });
	CHECK(replaced.text == "--bb----c\r\n--");
	CHECK(positions == std::vector<size_t>{ 0, 1, 3, 5, 7, 9, 10, 12, 12, 14, 15 });

	// 一致の途中は、置き換えた文字の先頭へ。消したものの後ろは、前に詰まる
	positions = { 3, 8, 11 };
	replaced = replace("b+,|\\n", "", { { 0, body.size() } }, positions);
	CHECK(replaced.range == Match{ 2, 9 });
	CHECK(replaced.text == ",c");
	CHECK(positions == std::vector<size_t>{ 2, 4, 6 });

	// 長さ0の一致では、入れた文字の後ろへ
	positions = { 0, 7, 9 };
	replaced = replace("^|$", "・", { { 0, body.size() } }, positions);
	CHECK(Applied(body, replaced) == "・a,bb,,c・\r\n・,d・");
	CHECK(positions == std::vector<size_t>{ 3, 13, 18 });

	// 範囲ごとに数える
	positions = { 11 };
	replaced = replace("\\w", "<$0>", { { 0, 1 }, { 3, 6 }, { 9, 11 } }, positions);
	CHECK(replaced.count == 3);
	CHECK(replaced.range == Match{ 0, 11 });
	CHECK(replaced.text == "<a>,b<b>,,c\r\n,<d>");
	CHECK(positions == std::vector<size_t>{ 17 });

	// 一致がなければ、何も変えない
	positions = { 0, 5, 11 };
	for (const std::vector<Match> &ranges : { std::vector<Match>{ { 0, body.size() } }, std::vector<Match>{} }) {
		replaced = replace("z", "", ranges, positions);
		CHECK(replaced.count == 0);
		CHECK(replaced.range == Match{});
		CHECK(replaced.text == "");
		CHECK(replaced.error == "");
		CHECK(positions == std::vector<size_t>{ 0, 5, 11 });
	}
}

TEST_CASE("乱数で作った置き換えで、位置の先の文字が変わらない") {
	Random random;
	for (int i = 0; i < 10'000; i++) {
		const std::string body = Mixed(random.Body()), text = random.Expression(true);
		const Pattern pattern(text, body);
		const search::Replacement replacement(random.With(), pattern.regex, "\n");
		if (!pattern.regex.Error().empty() || !replacement.Error().empty()) {
			continue;
		}
		CAPTURE(body);
		CAPTURE(text);
		const std::vector<size_t> before = Boundaries(body);
		std::vector<size_t> after = before;
		const Match all = { 0, body.size() };
		const search::Replaced replaced = search::ReplaceAll(body, { all }, [&](Match range) { return pattern.Walk(range); }, replacement, after, Clock::now() + 1min);
		if (!replaced.error.empty()) {
			continue;
		}
		const std::string result = Applied(body, replaced);
		const std::vector<Match> matches = Collect(*pattern.Walk(all), body);
		REQUIRE(replaced.count == static_cast<int>(matches.size()));
		REQUIRE(after.size() == before.size());
		REQUIRE(std::is_sorted(after.begin(), after.end()));
		auto next = matches.begin();
		for (size_t k = 0; k < before.size(); k++) {
			while (next != matches.end() && next->end <= before[k]) {
				next++;
			}
			// 次の一致まで続く文字が、そのまま残っている
			const size_t kept = next == matches.end() ? npos : next->start - std::min(before[k], next->start);
			REQUIRE(result.compare(after[k], kept, body, before[k], kept) == 0);
			if (next == matches.end()) {
				REQUIRE(result.size() - after[k] == body.size() - before[k]);
			}
		}
	}
}

TEST_CASE("重すぎる式は、本文を変えずに止める") {
	const std::string body = "x\n" + std::string(60, 'a') + "b\n";
	for (const char *text : { "(a+)+$|x", "(a+)+\\n|x", "(a|aa)+$|x" }) {
		CAPTURE(text);
		const Pattern pattern(text, body);
		const auto walk = [&](Match range) { return pattern.Walk(range); };
		const auto walker = walk({ 0, body.size() });
		Match match;
		CHECK(walker->Next(body, match, Clock::now() + 1min) == Step::Found);
		CHECK(walker->Next(body, match, Clock::now() + 1min) == Step::Failed);
		std::vector<size_t> positions = { 0, 5 };
		const search::Replaced replaced = search::ReplaceAll(body, { { 0, body.size() } }, walk, search::Replacement("long"), positions, Clock::now() + 1min);
		CHECK(replaced.error == "式が重すぎるため止めました");
		CHECK(replaced.count == 0);
		CHECK(replaced.text == "");
		CHECK(positions == std::vector<size_t>{ 0, 5 });
	}
	// 止める重さは、規則と同じ
	int stopped = 0;
	for (size_t length = 15; length < 25; length++) {
		const std::string line = std::string(length, 'a') + "b";
		const std::string error = Replace(line, "(a+)+$", "", "\n").error;
		CHECK(error == rules::ReplaceAll(line, "(a+)+$", "").error);
		stopped += !error.empty();
	}
	CHECK(stopped > 0);
	CHECK(stopped < 10);
}

TEST_CASE("1回の照合は軽くても、時間が来たら止める") {
	std::string lines;
	for (int i = 0; i < 20'000; i++) {
		lines += "aaaaaaaaaaaaaaaaaaaaaaaa!\n";
	}
	const std::string line(400'000, 'a');
	const struct {
		const char *name;
		const std::string *source;
		const char *text;
	} table[] = { { "行の数だけ重なる", &lines, "(a|aa)+$" }, { "1つの長い行", &line, "a+[!?]" }, { "改行をまたぐ", &line, "a+[\\n?]" } };
	for (const auto &[name, source, text] : table) {
		CAPTURE(name);
		const std::string &body = *source;
		const Pattern pattern(text, body);
		std::vector<size_t> positions = { 3 };
		const auto start = Clock::now();
		const search::Replaced replaced = search::ReplaceAll(body, { { 0, body.size() } }, [&](Match range) { return pattern.Walk(range); }, search::Replacement(""), positions, start + 100ms);
		const double time = Milliseconds(start);
		std::printf("100msで止める（%s）：%.0f ms\n", name, time);
		CHECK(replaced.error == search::TooHeavy());
		CHECK(positions == std::vector<size_t>{ 3 });
		CHECK(time < 5000);
	}
	// もう過ぎていれば、軽い式でも始めない
	const Pattern pattern("a", line);
	Match match;
	CHECK(pattern.Walk({ 0, line.size() })->Next(line, match, Clock::now()) == Step::Pause);
}

TEST_CASE("前の一致と同じかを比べ続ける式も、時間が来たら止める") {
	Match match;
	const std::string same(300'000, '=');
	for (const char *text : { "(.+)\\1", "(?<a>.+)\\k<a>|\\n" }) {		// 比べる長さは、照合の上限に数えられない
		CAPTURE(text);
		const Pattern pattern(text, same, { false });
		const auto start = Clock::now();
		CHECK(pattern.Walk({ 0, same.size() })->Next(same, match, start + 8ms) == Step::Failed);
		CHECK(Milliseconds(start) < 2000);
	}
	// 囲めない式も、途中で止まる
	const std::string digits(6'000'000, '1');
	for (const char *text : { "(?x) \\d+ , # 説明", "\\d+,|\\Qx" }) {
		CAPTURE(text);
		const Pattern pattern(text, digits);
		// PCがたまたま止まると、1か所の照合が終わらない式とみなすことがある。続けては起きない
		Step step = Step::Failed;
		for (int i = 0; i < 3 && step == Step::Failed; i++) {
			const auto start = Clock::now();
			step = pattern.Walk({ 0, digits.size() })->Next(digits, match, start + 50ms);
			CHECK(Milliseconds(start) < 2000);
		}
		CHECK(step == Step::Pause);
	}
	// 長い行でも、1か所ずつは軽い式なら、最後まで進める
	Random random;
	std::string letters;
	while (letters.size() < 3'000'000) {
		letters += static_cast<char>('a' + random.Below(26));
	}
	letters += "aXa";
	for (const char *text : { "(.)[A-Z]\\1", "(.).?[A-Z]\\1", "(.).{0}.?[A-Z]\\1", "((.))[A-Z]\\1" }) {
		CAPTURE(text);
		const Pattern pattern(text, letters);
		const auto walker = pattern.Walk({ 0, letters.size() });
		int found = 0;
		Step step;
		while ((step = walker->Next(letters, match, Clock::now() + 8ms)) == Step::Found || step == Step::Pause) {
			found += step == Step::Found;
		}
		CHECK(step == Step::End);
		CHECK(found == 1);
	}
}

TEST_CASE("正しいUTF-8でない行には、一致がないものとして進む") {
	const std::string body = "a\xFF" "b\nab\na\xE3\x81\nあb\n\x80\nb";
	CHECK(Find(body, "\\w") == "4-5 5-6 11-14 14-15 18-19");
	CHECK(Find(body, "^") == "4-4 11-11 18-18");
	CHECK(Find(body, "$") == "6-6 15-15 19-19");
	CHECK(Find(body, "b|\\n") == "");	// 改行をまたぐ式は、本文全体で調べる
	CHECK(Find(body, "\\w", {}, Match{ 5, 19 }) == "5-6 11-14 14-15 18-19");

	// どんなバイト列でも落ちない
	Random random;
	const char *const parts[] = { "a", "b", "あ", "\n", "\r", "\r\n", "\xFF", "\x80", "\xE3\x81", "\xF0\x9F", "\xC0\x80", "\xED\xA0\x80", "\xF4\x90\x80\x80" };
	for (int i = 0; i < 20'000; i++) {
		std::string broken;
		for (size_t left = random.Below(12); left > 0; left--) {
			broken += random.Pick(parts);
		}
		const Pattern pattern(random.Expression(true), broken, { random.Below(2) == 0, random.Below(4) == 0 });
		if (!pattern.regex.Error().empty()) {
			continue;
		}
		const size_t start = random.Below(broken.size() + 1);
		const Match range = { start, start + random.Below(broken.size() - start + 1) };
		Step last;
		size_t end = range.start;
		for (const Match &match : Collect(*pattern.Walk(range), broken, &last)) {
			REQUIRE(match.start >= end);
			REQUIRE(match.end >= match.start);
			REQUIRE(match.end <= range.end);
			end = match.end;
		}
	}
}

TEST_CASE("10MBの速さ") {
	const std::string log = BigLog("\r\n"), line = BigLine();
	const size_t lines = static_cast<size_t>(std::count(log.begin(), log.end(), '\n'));
	const size_t items = static_cast<size_t>(std::count(line.begin(), line.end(), '{'));
	const struct {
		const char *name;
		const std::string *source;
		const char *text, *with;
		size_t count;
	} table[] = {
		{ "日付", &log, "(\\d{4})-(\\d\\d)-(\\d\\d)", "$1/$2/$3", lines },
		{ "行頭", &log, "^", "・", lines },
		{ "行末", &log, "$", "。", lines },
		{ "語", &log, "[^ ]+", "\"$0\"", lines * 5 },
		{ "ない語", &log, "error", "", 0 },
		{ "ない形", &log, "\\w+@\\w+", "", 0 },
		{ "行末の空白", &log, "\\s+$", "", 0 },
		{ "改行", &log, "\\r\\n", ",", lines },
		{ "空行", &log, "^\\r\\n", "", 0 },
		{ "行ごと消す", &log, ".*\\r\\n", "", lines },
		{ "語から行末まで", &log, "info.*\\r\\n", "x\\r\\n", lines },	// 大文字の I は、本文に1つもない
		{ "改行をまたぐ、ない語", &log, "error\\r\\n", "", 0 },
		{ "1行のJSONの名前", &line, "name\":\"([^\"]*)", "$1", items },	// 大文字の N も
		{ "1行のJSONを改行する", &line, "\\},", "$0\\r\\n", items },
	};
	for (const auto &[name, source, text, with, expected] : table) {
		CAPTURE(name);
		const std::string &body = *source;
		const auto begin = Clock::now();
		const Pattern pattern(text, body, { false, false });
		const double prepare = Milliseconds(begin);

		// 画面で数えるときと同じく、8ミリ秒ずつ
		const auto walker = pattern.Walk({ 0, body.size() });
		size_t count = 0;
		double counting = 0, longest = 0;
		Match match;
		for (Step step = Step::Pause; step == Step::Pause && counting < 20'000;) {
			const auto slice = Clock::now();
			while ((step = walker->Next(body, match, slice + 8ms)) == Step::Found) {
				count++;
			}
			CHECK(step != Step::Failed);
			longest = std::max(longest, Milliseconds(slice));
			counting += Milliseconds(slice);
		}

		const auto start = Clock::now();
		std::vector<size_t> positions = { 0, body.size() / 2, body.size() };
		const search::Replaced replaced = search::ReplaceAll(body, { { 0, body.size() } }, [&](Match range) { return pattern.Walk(range); },
			search::Replacement(with, pattern.regex, "\r\n"), positions, start + 20s);
		const double replacing = Milliseconds(start);
		std::printf("10MBの%s（%zu件）：準備 %.0f ms、数える %.0f ms（最長 %.0f ms）、すべて置換 %.0f ms\n", name, count, prepare, counting, longest, replacing);
		CHECK(count == expected);
		CHECK(replaced.count == static_cast<int>(expected));
		CHECK(replaced.error == "");
		CHECK(prepare + counting < 10'000);
		CHECK(replacing < 10'000);
	}
}
