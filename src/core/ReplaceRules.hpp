// 検索と置換の規則。動作は replace_rules_test.cpp で確認済み。
// 本文はUTF-8。画面にもScintillaにも依存しない。
#pragma once
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rules {

struct Result {
	std::string text;	// 置換後の本文
	int count = 0;		// 置き換えた件数
	std::string error;	// 空でなければ失敗。画面にそのまま出す
};

// 検索の式を、改行をLFにそろえた本文向けに直す。\r\n、\r、\n、\R はすべて \n になる。
// 式に改行が出てきたら acrossLines を立てる（本文全体に当てる）。出てこなければ1行ずつ当てる。
inline std::string NormalisePattern(std::string_view pattern, bool &acrossLines) {
	acrossLines = false;
	std::string out;
	for (size_t i = 0; i < pattern.size(); i++) {
		if (pattern[i] != '\\' || i + 1 == pattern.size()) {
			out += pattern[i];
			continue;
		}
		const char next = pattern[++i];
		if (next == 'r' || next == 'n' || next == 'R') {
			acrossLines = true;
			out += "\\n";
			if (next == 'r' && pattern.substr(i + 1, 2) == "\\n") {
				i += 2;
			}
		} else {
			out += '\\';
			out += next;
		}
	}
	return out;
}

struct Piece {
	int group = -1;		// 0以上なら ( ) の番号。-1なら literal
	std::string literal;
};

// 置換の文字列を読む。知らない書き方は、そのままの文字として扱う（C:\Users などを壊さないため）。
inline std::optional<std::vector<Piece>> ParseReplacement(std::string_view text, int groupCount, std::string &error) {
	std::vector<Piece> pieces;
	std::string literal;
	const auto isDigit = [&](size_t at) { return at < text.size() && text[at] >= '0' && text[at] <= '9'; };
	const auto addGroup = [&](int number) {
		if (number > groupCount) {
			error = "$" + std::to_string(number) + " に当たる ( ) がありません";
			return false;
		}
		if (!literal.empty()) {
			pieces.push_back({ -1, literal });
			literal.clear();
		}
		pieces.push_back({ number, {} });
		return true;
	};
	for (size_t i = 0; i < text.size(); i++) {
		const char next = i + 1 < text.size() ? text[i + 1] : '\0';
		if (text[i] == '\\') {
			if (next == 'n') {
				literal += '\n';
				i++;
			} else if (next == 'r') {
				literal += '\n';
				i += text.substr(i + 2, 2) == "\\n" ? 3 : 1;
			} else if (next == 't') {
				literal += '\t';
				i++;
			} else if (next == '\\') {
				literal += '\\';
				i++;
			} else if (next >= '1' && next <= '9') {
				if (!addGroup(next - '0')) {
					return {};
				}
				i++;
			} else {
				literal += '\\';
			}
		} else if (text[i] == '$') {
			if (next == '$') {
				literal += '$';
				i++;
			} else if (isDigit(i + 1)) {
				// 2桁の番号は、その番号の ( ) があるときだけ2桁と読む
				int number = next - '0';
				size_t used = 1;
				if (number > 0 && isDigit(i + 2) && number * 10 + (text[i + 2] - '0') <= groupCount) {
					number = number * 10 + (text[i + 2] - '0');
					used = 2;
				}
				if (!addGroup(number)) {
					return {};
				}
				i += used;
			} else if (next == '{' && isDigit(i + 2)) {
				size_t at = i + 2;
				int number = 0;
				while (isDigit(at) && number < 1000) {
					number = number * 10 + (text[at++] - '0');
				}
				if (at < text.size() && text[at] == '}') {
					if (!addGroup(number)) {
						return {};
					}
					i = at;
				} else {
					literal += '$';
				}
			} else {
				literal += '$';
			}
		} else {
			literal += text[i];
		}
	}
	if (!literal.empty()) {
		pieces.push_back({ -1, literal });
	}
	return pieces;
}

inline std::string ErrorText(int code) {
	switch (code) {
	case PCRE2_ERROR_END_BACKSLASH: return "\\ で終わっています";
	case PCRE2_ERROR_UNKNOWN_ESCAPE: return "\\ の後に使えない文字があります";
	case PCRE2_ERROR_QUANTIFIER_OUT_OF_ORDER: return "{ } の中の大小が逆です";
	case PCRE2_ERROR_MISSING_SQUARE_BRACKET: return "[ が閉じられていません";
	case PCRE2_ERROR_CLASS_RANGE_ORDER: return "[ ] の中の範囲が逆です";
	case PCRE2_ERROR_QUANTIFIER_INVALID: return "* + ? の前に文字がありません";
	case PCRE2_ERROR_MISSING_CLOSING_PARENTHESIS: return "( が閉じられていません";
	case PCRE2_ERROR_BAD_SUBPATTERN_REFERENCE: return "番号に当たる ( ) がありません";
	case PCRE2_ERROR_UNMATCHED_CLOSING_PARENTHESIS: return ") に対応する ( がありません";
	case PCRE2_ERROR_MATCHLIMIT:
	case PCRE2_ERROR_DEPTHLIMIT:
	case PCRE2_ERROR_HEAPLIMIT: return "式が重すぎるため止めました";
	default: return "式に誤りがあります";
	}
}

inline Result ReplaceAll(const std::string &source, std::string_view pattern, std::string_view replacement, bool ignoreCase = false) {
	Result result;

	// 本文の改行をLFにそろえた写しを作る。書き戻すときに元の改行へ戻す
	const bool crlf = source.find("\r\n") != std::string::npos || source.find('\n') == std::string::npos;
	std::string lf;
	lf.reserve(source.size());
	for (size_t i = 0; i < source.size(); i++) {
		if (source[i] != '\r' || i + 1 == source.size() || source[i + 1] != '\n') {
			lf += source[i];
		}
	}

	bool acrossLines = false;
	const std::string normalised = NormalisePattern(pattern, acrossLines);
	const std::unique_ptr<pcre2_compile_context, decltype(&pcre2_compile_context_free)> compileContext(pcre2_compile_context_create(nullptr), pcre2_compile_context_free);
	pcre2_set_newline(compileContext.get(), PCRE2_NEWLINE_LF);
	int code = 0;
	PCRE2_SIZE errorAt = 0;
	const uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_MULTILINE | PCRE2_NEVER_BACKSLASH_C | (ignoreCase ? PCRE2_CASELESS : 0);
	const std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)> compiled(
		pcre2_compile(reinterpret_cast<PCRE2_SPTR>(normalised.data()), normalised.size(), options, &code, &errorAt, compileContext.get()), pcre2_code_free);
	if (!compiled) {
		result.error = ErrorText(code);
		return result;
	}
	uint32_t groupCount = 0;
	pcre2_pattern_info(compiled.get(), PCRE2_INFO_CAPTURECOUNT, &groupCount);
	const auto pieces = ParseReplacement(replacement, static_cast<int>(groupCount), result.error);
	if (!pieces) {
		return result;
	}

	const std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> match(pcre2_match_data_create_from_pattern(compiled.get(), nullptr), pcre2_match_data_free);
	const std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)> matchContext(pcre2_match_context_create(nullptr), pcre2_match_context_free);
	pcre2_set_match_limit(matchContext.get(), 1'000'000);

	// subject の中をすべて置き換えて out に足す
	const auto run = [&](std::string_view subject, std::string &out) {
		size_t at = 0;
		size_t copied = 0;
		uint32_t retry = 0;	// 長さ0で一致した直後だけ、同じ位置で長さ1以上の一致を探す
		while (at <= subject.size()) {
			// 本文は最初に正しいUTF-8だと確かめてある。毎回調べさせると、大きな本文で極端に遅くなる
			const int found = pcre2_match(compiled.get(), reinterpret_cast<PCRE2_SPTR>(subject.data()), subject.size(), at, retry | PCRE2_NO_UTF_CHECK, match.get(), matchContext.get());
			if (found == PCRE2_ERROR_NOMATCH) {
				if (!retry || at == subject.size()) {
					break;
				}
				retry = 0;
				do {	// 1文字進む
					at++;
				} while (at < subject.size() && (static_cast<unsigned char>(subject[at]) & 0xC0) == 0x80);
				continue;
			}
			if (found < 0) {
				result.error = ErrorText(found);
				return false;
			}
			const PCRE2_SIZE *range = pcre2_get_ovector_pointer(match.get());
			out.append(subject.substr(copied, range[0] - copied));
			for (const Piece &piece : *pieces) {
				if (piece.group < 0) {
					out += piece.literal;
				} else if (range[2 * piece.group] != PCRE2_UNSET) {
					out.append(subject.substr(range[2 * piece.group], range[2 * piece.group + 1] - range[2 * piece.group]));
				}
			}
			result.count++;
			copied = at = range[1];
			retry = range[0] == range[1] ? (PCRE2_NOTEMPTY_ATSTART | PCRE2_ANCHORED) : 0;
		}
		out.append(subject.substr(copied));
		return true;
	};

	std::string out;
	if (acrossLines) {
		if (!run(lf, out)) {
			return result;
		}
	} else {
		// 1行ずつ。改行は渡さない。最後の改行の後の空は、行として数えない
		for (size_t begin = 0; begin < lf.size();) {
			const size_t end = lf.find('\n', begin);
			const size_t length = (end == std::string::npos ? lf.size() : end) - begin;
			if (!run(std::string_view(lf).substr(begin, length), out)) {
				return result;
			}
			if (end == std::string::npos) {
				break;
			}
			out += '\n';
			begin = end + 1;
		}
	}

	if (crlf) {
		for (const char c : out) {
			if (c == '\n') {
				result.text += '\r';
			}
			result.text += c;
		}
	} else {
		result.text = std::move(out);
	}
	return result;
}

}
