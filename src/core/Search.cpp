#include "Search.hpp"

#include "ReplaceRules.hpp"

#include <algorithm>
#include <utility>

using namespace std::chrono_literals;

namespace search {

namespace {

constexpr auto grace = 300ms;		// 1か所の照合が、止める時刻をこれだけ過ぎても終わらなければ、重すぎるとみなす

using Code = std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)>;
using MatchData = std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)>;
using MatchContext = std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)>;

PCRE2_SPTR Units(std::string_view text) {
	return reinterpret_cast<PCRE2_SPTR>(text.data());
}

Code Compile(std::string_view pattern, bool matchCase, bool word, int &error, uint32_t more = 0) {
	const std::unique_ptr<pcre2_compile_context, decltype(&pcre2_compile_context_free)> context(pcre2_compile_context_create(nullptr), pcre2_compile_context_free);
	pcre2_set_newline(context.get(), PCRE2_NEWLINE_LF);
	if (word) {
		pcre2_set_compile_extra_options(context.get(), PCRE2_EXTRA_MATCH_WORD);	// \b(?:式)\b と同じ。誤りの理由は、囲む前の式のものになる
	}
	const uint32_t options = PCRE2_UTF | PCRE2_UCP | PCRE2_MULTILINE | PCRE2_NEVER_BACKSLASH_C | (matchCase ? 0u : PCRE2_CASELESS) | more;
	PCRE2_SIZE at = 0;
	return Code(pcre2_compile(Units(pattern), pattern.size(), options, &error, &at, context.get()), pcre2_code_free);
}

// 先頭の \s を、同じ文字に一致する [\h\v] に書き直す。
// \s のままだと、照合を始められる文字を先に絞れず、1文字ごとに照合を始めるので、長い本文では何倍も遅い
std::string Quicken(std::string pattern) {
	const size_t first = pattern.find_first_not_of('(');
	if (first != std::string::npos && pattern.compare(first, 2, "\\s") == 0) {
		pattern.replace(first, 2, "[\\h\\v]");
	}
	return pattern;
}

// 文字の途中なら、次の文字の先頭
size_t CharHead(std::string_view text, size_t position) {
	while (position < text.size() && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80) {
		position++;
	}
	return position;
}

// 行の先頭か。CRLFの間は違う。position は、本文の終わりより前
bool IsLineHead(std::string_view body, size_t position) {
	return position == 0 || body[position - 1] == '\n' || (body[position - 1] == '\r' && body[position] != '\n');
}

}

std::string TooHeavy() {
	return rules::ErrorText(PCRE2_ERROR_MATCHLIMIT);
}

struct Regex::Compiled {
	Code code;
};

Regex::Regex(std::string_view pattern, bool matchCase, bool word) {
	const std::string normalised = Quicken(rules::NormalisePattern(pattern, acrossLines));
	int code = 0;
	Code plain = Compile(normalised, matchCase, word, code);
	if (!plain) {
		error = rules::ErrorText(code);
		return;
	}
	uint32_t count = 0;
	pcre2_pattern_info(plain.get(), PCRE2_INFO_CAPTURECOUNT, &count);
	groupCount = static_cast<int>(count);

	// 照合を始める位置ごとに State::Interrupt を呼ばせ、長い本文でも途中で止められるようにする。
	// 止めて続けると意味が変わる \G のある式は、そのまま使う
	if (normalised.find("\\G") == std::string::npos) {
		std::string prefix = "(?C)";
		uint32_t first = 0;
		pcre2_pattern_info(plain.get(), PCRE2_INFO_FIRSTCODETYPE, &first);
		if (first == 1) {
			// 最初の文字が決まっていて大文字小文字を区別しないと、照合を呼ぶたびに、大文字と小文字の両方を本文の終わりまで探す。
			// 片方がない本文では極端に遅いので、一致することのない枝を足して、この探し方を使わせない
			prefix += "(?:\\x00(?!))?+";
		}
		// \1 などで前と同じ文字かを比べる長さは、照合の上限に数えられない。照合の途中でも呼ばせて、時間を見る
		uint32_t reference = 0;
		pcre2_pattern_info(plain.get(), PCRE2_INFO_BACKREFMAX, &reference);
		Code stoppable = Compile(prefix + "(?:" + normalised + ")", matchCase, word, code, reference > 0 ? PCRE2_AUTO_CALLOUT : 0u);
		if (!stoppable) {
			stoppable = Compile(normalised, matchCase, word, code, PCRE2_AUTO_CALLOUT);		// 囲めない式。\Q で終わるものなど
		}
		if (stoppable) {
			plain = std::move(stoppable);
		}
	}
	compiled.reset(new Compiled{ std::move(plain) });
}

Regex::~Regex() = default;

Flat::Flat(std::string_view body) {
	text.reserve(body.size());
	for (size_t at = 0;;) {
		const size_t cr = body.find('\r', at);
		text.append(body.substr(at, cr - at));
		if (cr == std::string_view::npos) {
			break;
		}
		at = cr + 1;
		if (at < body.size() && body[at] == '\n') {
			removed.push_back(text.size());
		} else {
			text += '\n';
		}
	}
	// 照合のたびに調べさせると、範囲の数だけ本文の終わりまで調べ直す。空の式を当てて、1回で済ませる
	int code = 0;
	const Code empty = Compile({}, true, false, code);
	const MatchData data(pcre2_match_data_create_from_pattern(empty.get(), nullptr), pcre2_match_data_free);
	valid = pcre2_match(empty.get(), Units(text), text.size(), 0, 0, data.get(), nullptr) >= 0;
}

size_t Flat::ToBody(size_t position) const {
	return position + static_cast<size_t>(std::lower_bound(removed.begin(), removed.end(), position) - removed.begin());
}

size_t Flat::FromBody(size_t position) const {
	// removed[i] の \r は、本文では removed[i] + i にある
	const auto after = std::partition_point(removed.begin(), removed.end(), [&](const size_t &at) {
		return at + static_cast<size_t>(&at - removed.data()) < position;
	});
	return position - static_cast<size_t>(after - removed.begin());
}

struct RegexWalker::State {
	const pcre2_code *code;
	const Flat *flat;		// 空なら1行ずつ
	Match range;
	size_t next;			// 次に開く行の先頭。最初は範囲の先頭。写しを開いた後は npos
	MatchData data;
	MatchContext context;
	std::vector<Match> groups;
	Clock::time_point until;
	unsigned starts = 0;	// 呼ばれた回数。分けて数えないと、時計を見るのが、いつもどちらか一方になる
	unsigned steps = 0;
	bool heavy = false;		// 1か所の照合が終わらない

	// 今当てている所。1行か、写しの全体。at と stop は、その先頭から数える
	bool open = false;
	size_t begin = 0;
	size_t length = 0;
	size_t at = 0;			// 次に照合を始める位置
	size_t stop = 0;		// 照合を始めてよいのは、ここより前
	uint32_t retry = 0;		// 長さ0で一致した直後だけ、同じ位置で長さ1以上の一致を探す
	uint32_t checked = 0;	// 正しいUTF-8だと分かった後は、調べさせない。毎回調べると、極端に遅くなる

	State(const Regex &regex, const Flat *lf, Match within)
		: code(regex.compiled->code.get()), flat(regex.acrossLines ? lf : nullptr), range(within), next(within.start),
		  data(pcre2_match_data_create_from_pattern(code, nullptr), pcre2_match_data_free),
		  context(pcre2_match_context_create(nullptr), pcre2_match_context_free), groups(static_cast<size_t>(regex.groupCount) + 1) {
		pcre2_set_match_limit(context.get(), 1'000'000);
		pcre2_set_callout(context.get(), Interrupt, this);
	}

	bool Open(std::string_view body);
	static int Interrupt(pcre2_callout_block *block, void *data);
};

// 次の行を開く。写しなら、1回だけ全体を開く。範囲の中にもうなければ false
bool RegexWalker::State::Open(std::string_view body) {
	retry = 0;
	if (flat) {
		if (!flat->valid || next == std::string_view::npos) {
			return false;
		}
		next = std::string_view::npos;
		checked = PCRE2_NO_UTF_CHECK;
		at = flat->FromBody(range.start);
		if (flat->ToBody(at) < range.start) {
			at++;	// CRLFの間から始まる。その改行は範囲に収まらない
		}
		at = CharHead(flat->text, at);
		stop = flat->FromBody(range.end);
		if (range.end == body.size() || !IsLineHead(body, range.end)) {
			stop++;
		}
		open = true;
		return true;
	}
	if (next >= body.size()) {
		return false;
	}
	begin = next;
	while (!IsLineHead(body, begin)) {
		begin--;
	}
	if (begin >= range.end) {
		return false;
	}
	size_t end = begin;
	while (end < body.size() && body[end] != '\r' && body[end] != '\n') {
		end++;
	}
	length = end - begin;
	at = next - begin;
	stop = std::min(length, range.end - begin) + 1;
	next = end + (body.substr(end, 2) == "\r\n" ? 2 : 1);
	checked = 0;
	open = true;
	return true;
}

// 照合を始める位置ごとに呼ばれる。式によっては、照合の途中でも呼ばれる。0を返すと続ける
int RegexWalker::State::Interrupt(pcre2_callout_block *block, void *data) {
	State &state = *static_cast<State *>(data);
	if ((block->callout_flags & PCRE2_CALLOUT_STARTMATCH) == 0) {
		// ここで止めても、同じ位置からやり直すことになる
		state.heavy = ++state.steps % 8 == 0 && Clock::now() >= state.until + grace;
		return state.heavy ? PCRE2_ERROR_CALLOUT : 0;
	}
	if (block->start_match < state.stop && (++state.starts % 8 != 0 || Clock::now() < state.until)) {
		return 0;
	}
	state.at = block->start_match;
	return PCRE2_ERROR_CALLOUT;
}

RegexWalker::RegexWalker(const Regex &regex, const Flat *flat, Match range) : state(std::make_unique<State>(regex, flat, range)) {}

RegexWalker::~RegexWalker() = default;

const std::vector<Match> &RegexWalker::Groups() const {
	return state->groups;
}

Walker::Step RegexWalker::Next(std::string_view body, Match &match, Clock::time_point until) {
	State &s = *state;
	s.until = until;
	while (s.open || s.Open(body)) {
		if (s.at >= s.stop) {
			s.open = false;
			continue;
		}
		if (Clock::now() >= until) {
			return Step::Pause;
		}
		const std::string_view subject = s.flat ? s.flat->Text() : body.substr(s.begin, s.length);
		const int found = pcre2_match(s.code, Units(subject), subject.size(), s.at, s.retry | s.checked, s.data.get(), s.context.get());
		s.checked = PCRE2_NO_UTF_CHECK;
		if (found == PCRE2_ERROR_CALLOUT && !s.heavy) {
			continue;	// at は、止めた所まで進んでいる
		}
		if (found == PCRE2_ERROR_NOMATCH && s.retry != 0) {
			s.retry = 0;
			s.at = CharHead(subject, s.at + 1);
			continue;
		}
		const bool broken = (found <= PCRE2_ERROR_UTF8_ERR1 && found >= PCRE2_ERROR_UTF8_ERR21) || found == PCRE2_ERROR_BADUTFOFFSET;
		if (found == PCRE2_ERROR_NOMATCH || broken) {
			s.open = false;
			continue;
		}
		if (found < 0) {
			return Step::Failed;
		}
		const PCRE2_SIZE *offsets = pcre2_get_ovector_pointer(s.data.get());
		const auto toBody = [&](size_t position) { return s.flat ? s.flat->ToBody(position) : s.begin + position; };
		if (offsets[0] >= s.stop || toBody(offsets[1]) > s.range.end) {
			s.open = false;
			continue;
		}
		for (size_t i = 0; i < s.groups.size(); i++) {
			const bool used = offsets[2 * i] != PCRE2_UNSET;
			s.groups[i] = used ? Match{ toBody(offsets[2 * i]), toBody(offsets[2 * i + 1]) } : Match{ std::string_view::npos, std::string_view::npos };
		}
		s.at = offsets[1];
		s.retry = offsets[0] == offsets[1] ? PCRE2_NOTEMPTY_ATSTART | PCRE2_ANCHORED : 0;
		match = s.groups[0];
		return Step::Found;
	}
	return Step::End;
}

Replacement::Replacement(std::string text) {
	pieces.push_back({ -1, std::move(text) });
}

Replacement::Replacement(std::string_view text, const Regex &regex, std::string_view eol) {
	const auto parsed = rules::ParseReplacement(text, regex.GroupCount(), error);
	if (!parsed) {
		return;
	}
	for (const rules::Piece &piece : *parsed) {
		std::string literal;
		for (const char c : piece.literal) {
			if (c == '\n') {
				literal += eol;
			} else {
				literal += c;
			}
		}
		pieces.push_back({ piece.group, std::move(literal) });
	}
}

void Replacement::Append(std::string_view body, const std::vector<Match> &groups, std::string &out) const {
	for (const Piece &piece : pieces) {
		if (piece.group < 0) {
			out += piece.literal;
		} else if (const Match &group = groups[static_cast<size_t>(piece.group)]; group.start != std::string_view::npos) {
			out += body.substr(group.start, group.end - group.start);
		}
	}
}

Replaced ReplaceAll(std::string_view body, const std::vector<Match> &ranges, const std::function<std::unique_ptr<Walker>(Match range)> &walk,
	const Replacement &replacement, std::vector<size_t> &positions, Clock::time_point until) {
	Replaced result;
	size_t copied = 0;	// ここまでは text に入れた
	std::vector<size_t> moved;
	const auto after = [&](size_t position) { return result.range.start + result.text.size() + position - copied; };
	for (const Match &range : ranges) {
		const std::unique_ptr<Walker> walker = walk(range);
		Match match;
		Walker::Step step;
		while ((step = walker->Next(body, match, until)) == Walker::Step::Found) {
			if (result.count++ == 0) {
				result.range.start = copied = match.start;
			}
			// 一致の途中にあった位置は、置き換えた文字の先頭へ移す
			while (moved.size() < positions.size() && positions[moved.size()] < match.end) {
				moved.push_back(after(std::min(positions[moved.size()], match.start)));
			}
			result.text += body.substr(copied, match.start - copied);
			replacement.Append(body, walker->Groups(), result.text);
			result.range.end = copied = match.end;
		}
		if (step != Walker::Step::End) {
			result = {};
			result.error = TooHeavy();
			return result;
		}
	}
	while (moved.size() < positions.size()) {
		moved.push_back(after(positions[moved.size()]));
	}
	positions = std::move(moved);
	return result;
}

}
