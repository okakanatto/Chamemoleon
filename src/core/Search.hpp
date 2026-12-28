#pragma once
#include <chrono>
#include <compare>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// 検索の一致を数え上げ、置き換えた後の本文を作る。規則は ReplaceRules.hpp のもの。
// 画面にもOSにも依存しない。本文はUTF-8で、改行の種類は混ざっていてよい。位置は、本文の先頭からのバイト数
namespace search {

using Clock = std::chrono::steady_clock;

std::string TooHeavy();		// 式が重すぎるか、時間が掛かりすぎて止めたときに、画面に出す文言

struct Match {
	size_t start = 0;
	size_t end = 0;
	auto operator<=>(const Match &) const = default;	// 小さい順は、見つかる順と同じ
};

// 範囲の中の一致を、前から順に1つずつ出す。途中で止めても、続きから進められる
class Walker {
public:
	enum class Step {
		Found,
		Pause,		// 時間が来た。もう一度呼ぶと続ける
		End,		// もうない
		Failed,		// 式が重すぎる。続けられない
	};
	virtual ~Walker() = default;
	// body は本文全体。作ったときと同じ中身を渡す。場所は変わっていてよい。until を過ぎていれば、進まずに Pause を返す
	virtual Step Next(std::string_view body, Match &match, Clock::time_point until) = 0;
	// 最後に出した一致の中の、( ) に当たる所。0番は一致の全体。当たらなかったものは start が npos
	virtual const std::vector<Match> &Groups() const = 0;
};

// 組み立てた正規表現
class Regex {
public:
	Regex(std::string_view pattern, bool matchCase, bool word);
	~Regex();
	Regex(const Regex &) = delete;
	Regex &operator=(const Regex &) = delete;

	const std::string &Error() const { return error; }	// 空でなければ、この式は使えない。そのまま画面に出す
	bool AcrossLines() const { return acrossLines; }	// 式に改行が出てくる。1行ずつではなく、本文全体に当てる
	int GroupCount() const { return groupCount; }

private:
	friend class RegexWalker;
	struct Compiled;
	std::unique_ptr<Compiled> compiled;
	std::string error;
	bool acrossLines = false;
	int groupCount = 0;
};

// 改行をLFにそろえた写し。改行をまたぐ式は、これに当てる。本文が変わったら作り直す
class Flat {
public:
	explicit Flat(std::string_view body);
	std::string_view Text() const { return text; }
	size_t ToBody(size_t position) const;		// 写しでの位置を、本文での位置に直す
	size_t FromBody(size_t position) const;		// CRLFの間は、その改行の先頭とみなす

private:
	friend class RegexWalker;
	std::string text;
	std::vector<size_t> removed;	// 取り除いた \r の、後ろの改行の位置。写しでの位置で、小さい順
	bool valid = false;				// 正しいUTF-8か。違えば、一致はないものとする
};

// range に丸ごと収まる一致を出す。
// 前後の文字は、範囲の外も見る（行の先頭の途中から始まる範囲で、^ は一致しない）。
// 範囲が行の先頭で終わるとき、そこでの長さ0の一致は出さない。その行は、範囲に入っていないとみなす
class RegexWalker : public Walker {
public:
	// regex は、Error() が空のもの。flat は、AcrossLines() のときだけ要る。どちらも、使い終わるまで残しておく
	RegexWalker(const Regex &regex, const Flat *flat, Match range);
	~RegexWalker() override;
	Step Next(std::string_view body, Match &match, Clock::time_point until) override;
	const std::vector<Match> &Groups() const override;

private:
	struct State;
	std::unique_ptr<State> state;
};

// 置き換える文字列
class Replacement {
public:
	explicit Replacement(std::string text);		// 書いたとおりの文字
	Replacement(std::string_view text, const Regex &regex, std::string_view eol);	// $1 や \n を読む。改行は eol になる
	const std::string &Error() const { return error; }	// 空でなければ使えない。そのまま画面に出す
	void Append(std::string_view body, const std::vector<Match> &groups, std::string &out) const;	// 1つの一致の、置き換えた後

private:
	struct Piece {
		int group = -1;			// 0以上なら ( ) の番号。-1なら literal
		std::string literal;
	};
	std::vector<Piece> pieces;
	std::string error;
};

struct Replaced {
	int count = 0;
	Match range;			// 本文の、入れ替える所。最初の一致の先頭から、最後の一致の末尾まで
	std::string text;		// 入れ替える中身
	std::string error;		// 空でなければ、途中で止めた。本文を変えてはならない。そのまま画面に出す
};

// 範囲ごとに walk で数え上げ、すべて置き換えた結果を作る。ranges は小さい順で、重ならない。
// positions は小さい順の、本文での位置。置き換えた後の位置に直す
Replaced ReplaceAll(std::string_view body, const std::vector<Match> &ranges, const std::function<std::unique_ptr<Walker>(Match range)> &walk,
	const Replacement &replacement, std::vector<size_t> &positions, Clock::time_point until);

}
