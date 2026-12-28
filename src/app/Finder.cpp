#include "Finder.hpp"

#include <Scintilla.h>

#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

using namespace std::chrono_literals;

namespace {

using search::Clock;
using search::Match;
using Step = search::Walker::Step;

constexpr size_t npos = std::string_view::npos;
constexpr UINT waiting = 100;			// 最後の変更から、数え直すまでの間。ミリ秒
constexpr UINT interval = 10;			// 数える間隔。ミリ秒
constexpr auto slice = 8ms;				// 1回に数える時間
constexpr auto countTime = 20s;			// 数えるのをあきらめるまでの時間。どれも、超えたら、式が重すぎるとみなす
constexpr auto moveTime = 2s;
constexpr auto seekTime = 300ms;
constexpr auto replaceTime = 20s;
constexpr size_t block = 64 * 1024;		// 一度に探す長さ。途中で止められるようにする
constexpr size_t scopesLimit = 1'000'000;	// 控えておく選択範囲の、行の数の合計。矩形の範囲は、1つでも大きい
constexpr size_t longLine = 4096;		// これより長い行は、見えている所だけを塗る
constexpr char noMemory[] = "メモリーが足りないため止めました";

// 正規表現でない検索。改行を含まないので、どの行の先頭から始めても、同じ一致になる
class PlainWalker : public search::Walker {
public:
	PlainWalker(const Document &document, const Finder::Query &value, const Match &within)
		: direct(reinterpret_cast<SciFnDirect>(document.Send(SCI_GETDIRECTFUNCTION))), body(document.Send(SCI_GETDIRECTPOINTER)),
		  query(value), range(within), at(within.start), groups(1) {
		document.Send(SCI_SETSEARCHFLAGS, static_cast<WPARAM>((query.matchCase ? SCFIND_MATCHCASE : 0) | (query.word ? SCFIND_WHOLEWORD : 0)));
	}

	Step Next(std::string_view, Match &match, Clock::time_point until) override {
		// 大文字小文字を区別しないと、一致した所は、探した言葉より長いことがある。長くても、1文字あたり12倍には届かない
		const size_t overlap = query.text.size() * 12;
		while (at < range.end) {
			if (Clock::now() >= until) {
				return Step::Pause;
			}
			const size_t stop = std::min(at + block, range.end);
			direct(body, SCI_SETTARGETRANGE, at, static_cast<sptr_t>(std::min(stop + overlap, range.end)));
			const sptr_t found = direct(body, SCI_SEARCHINTARGET, query.text.size(), reinterpret_cast<sptr_t>(query.text.data()));
			if (found >= 0) {
				match = { static_cast<size_t>(found), static_cast<size_t>(direct(body, SCI_GETTARGETEND, 0, 0)) };
				groups[0] = match;
				at = match.end;
				// 大文字小文字を区別すると、終わりにかかる一致も出てくる
				return at <= range.end ? Step::Found : Step::End;
			}
			at = stop;
		}
		return Step::End;
	}

	const std::vector<Match> &Groups() const override {
		return groups;
	}

private:
	const SciFnDirect direct;		// 件数が多いと、SendMessage では間に合わない
	const sptr_t body;
	const Finder::Query &query;
	const Match range;
	size_t at;
	std::vector<Match> groups;
};

// match の次の一致は、これか、これより後
Match After(const Match &match) {
	return { match.end, match.end + (match.start == match.end ? 1 : 0) };
}

Finder::Result Failure(std::string error) {
	Finder::Result result;
	result.error = std::move(error);
	return result;
}

}

Finder::Finder(HWND window) : owner(window) {}

Finder::~Finder() {
	Stop();
}

size_t Finder::Ask(UINT message, size_t first, size_t second) const {
	return static_cast<size_t>(document->Send(message, first, static_cast<LPARAM>(second)));
}

bool Finder::Usable() const {
	return document && document->Window() && !query.text.empty() && (!regex || regex->Error().empty());
}

std::string_view Finder::Body() {
	const char *const text = reinterpret_cast<const char *>(document->Send(SCI_GETCHARACTERPOINTER));
	if (!text) {
		throw std::bad_alloc();
	}
	const std::string_view body(text, Ask(SCI_GETLENGTH));
	if (!flat && AcrossLines()) {
		flat = std::make_unique<search::Flat>(body);
	}
	return body;
}

std::vector<Match> Finder::Ranges() const {
	return Scoped() ? notes.scope : std::vector<Match>{ { 0, Ask(SCI_GETLENGTH) } };
}

std::vector<Match> Finder::Selected(const Match &within) const {
	const size_t rows = Ask(SCI_GETSELECTIONS);
	const bool downward = Ask(SCI_GETSELECTIONNSTART) <= Ask(SCI_GETSELECTIONNSTART, rows - 1);	// 矩形選択は、下から上へ並ぶこともある
	const auto at = [&](size_t row) {
		const size_t number = downward ? row : rows - 1 - row;
		return Match{ Ask(SCI_GETSELECTIONNSTART, number), Ask(SCI_GETSELECTIONNEND, number) };
	};
	// 何万行も選んでいることがあるので、within より前は飛ばす
	size_t first = 0;
	for (size_t last = rows; first < last;) {
		const size_t middle = first + (last - first) / 2;
		if (at(middle).end <= within.start) {
			first = middle + 1;
		} else {
			last = middle;
		}
	}
	std::vector<Match> ranges;
	for (; first < rows; first++) {
		const Match range = at(first);
		if (range.start >= within.end) {
			break;
		}
		if (range.start < range.end) {
			ranges.push_back(range);
		}
	}
	return ranges;
}

size_t Finder::LineHead(size_t position) const {
	return Ask(SCI_POSITIONFROMLINE, Ask(SCI_LINEFROMPOSITION, position));
}

size_t Finder::LineTail(size_t position) const {
	return Ask(SCI_POSITIONFROMLINE, Ask(SCI_LINEFROMPOSITION, position) + 1);
}

bool Finder::AcrossLines() const {
	return regex && regex->AcrossLines();
}

size_t Finder::WalkHead(const Match &range, size_t position) const {
	return AcrossLines() ? range.start : std::max(range.start, LineHead(position));
}

std::unique_ptr<search::Walker> Finder::Walk(const Match &range) const {
	if (regex) {
		return std::make_unique<search::RegexWalker>(*regex, flat.get(), range);
	}
	return std::make_unique<PlainWalker>(*document, query, range);
}

void Finder::Attach(Document *value, bool visible) {
	Stop();
	if (document) {
		Fill(Document::matchIndicator, {});
		Fill(Document::currentIndicator, {});
	}
	const auto unscope = [](Notes &each) {
		each.scope.clear();
		each.scopes.clear();
	};
	if (document != value) {
		std::erase_if(others, [](const auto &each) { return !IsWindow(each.first); });	// 閉じた本文
		if (document) {
			others[document->Window()] = std::exchange(notes, {});
		}
		document = value;
		if (document) {
			notes = std::exchange(others[document->Window()], {});
		}
		current.reset();
		seen = { npos, npos };
	} else {
		unscope(notes);
	}
	show = visible;
	if (!show) {
		unscope(notes);
		for (auto &each : others) {
			unscope(each.second);
		}
	}
	if (document) {
		Follow();
	}
	Restart();
}

void Finder::SetQuery(const Query &value) {
	if (query == value) {
		return;
	}
	if (document) {
		Follow();
		Fill(Document::matchIndicator, {});
	}
	Stop();
	current.reset();
	settings++;
	query = value;
	regex.reset();
	if (query.regex && !query.text.empty()) {
		regex = std::make_unique<search::Regex>(query.text, query.matchCase, query.word);
	}
	Restart();
}

const std::string &Finder::Error() const {
	return error;
}

Finder::Count Finder::Current() const {
	return count;
}

bool Finder::OnMatch() {
	if (document) {
		Follow();
	}
	return current.has_value();
}

bool Finder::SetScope(bool on) {
	if (!document || (!on && !Scoped())) {
		return false;
	}
	Follow();
	std::vector<Match> ranges = on && !current ? Selected({ 0, npos }) : std::vector<Match>();
	if (ranges.empty() == on) {
		return Scoped();	// 選んでいない。すでにオンなら、そのまま
	}
	settings++;
	notes.scope = std::move(ranges);
	notes.scopes.clear();
	// 次の変更が、前のものとまとまって元に戻ると、範囲を決める前の本文まで戻ってしまう
	Ask(SCI_BEGINUNDOACTION);
	Ask(SCI_ENDUNDOACTION);
	Fill(Document::matchIndicator, {});
	Restart();
	return Scoped();
}

void Finder::Restart() {
	Stop();
	matches = {};
	finished = false;
	next = 0;
	spent = {};
	complete = false;
	error = regex ? regex->Error() : std::string();
	if (show && Usable()) {
		stage = Stage::Counting;
		SetTimer(owner, timer, interval, nullptr);
		Advance();
	}
	Paint();
	Report();
}

void Finder::Stop() {
	stage = Stage::Stopped;
	KillTimer(owner, timer);
	walker.reset();
	flat.reset();
}

void Finder::Tick() {
	if (stage == Stage::Waiting) {
		Restart();
	} else if (stage == Stage::Counting) {
		Advance();
		Paint();
		Report();
	}
}

void Finder::Advance() {
	const Time start = Clock::now();
	Step step = Step::End;
	try {
		const std::string_view body = Body();
		const std::vector<Match> ranges = Ranges();
		while (next < ranges.size()) {
			if (!walker) {
				walker = Walk(ranges[next]);
			}
			Match match;
			step = walker->Next(body, match, start + slice);
			if (step == Step::End) {
				walker.reset();
				next++;
			} else if (step == Step::Found && matches.size() < countLimit) {
				matches.push_back(match);
			} else {
				break;
			}
		}
	} catch (const std::bad_alloc &) {
		step = Step::Found;		// 数えた所までにする
	}
	if (step == Step::Pause) {
		spent += Clock::now() - start;
		if (spent < countTime) {
			return;
		}
		step = Step::Failed;
	}
	if (step == Step::Failed) {
		error = search::TooHeavy();
	}
	finished = step == Step::End;
	Stop();
}

// 窓に見えている範囲。少なくとも1つはある
std::vector<Match> Finder::Visible() const {
	const size_t top = Ask(SCI_GETFIRSTVISIBLELINE);
	const size_t rows = Ask(SCI_LINESONSCREEN) + 1;
	const size_t last = std::min(Ask(SCI_DOCLINEFROMVISIBLE, top + rows), Ask(SCI_GETLINECOUNT) - 1);
	std::vector<Match> parts;
	for (size_t line = std::min(Ask(SCI_DOCLINEFROMVISIBLE, top), last); line <= last; line++) {
		Match part = { Ask(SCI_POSITIONFROMLINE, line), Ask(SCI_POSITIONFROMLINE, line + 1) };
		if (part.end - part.start > longLine) {
			RECT client = {};
			GetClientRect(document->Window(), &client);
			const size_t height = Ask(SCI_TEXTHEIGHT);
			const size_t first = std::max(Ask(SCI_VISIBLEFROMDOCLINE, line), top) - top;
			const size_t end = std::min(Ask(SCI_VISIBLEFROMDOCLINE, line + 1) - top, rows);
			// 端の文字が切れていても塗れるよう、前後に少し広げる
			constexpr size_t margin = 16;
			part.start = std::max(Ask(SCI_POSITIONFROMPOINT, 0, first * height), part.start + margin) - margin;
			part.end = std::min(Ask(SCI_POSITIONFROMPOINT, static_cast<size_t>(client.right), std::max<size_t>(end, 1) * height - 1) + margin, part.end);
			part.start = std::min(part.start, part.end);
		}
		if (!parts.empty() && parts.back().end == part.start) {
			parts.back().end = part.end;
		} else {
			parts.push_back(part);
		}
	}
	return parts;
}

// parts の中の一致を集める。まだ分からない所が残っていれば false
bool Finder::Collect(const std::vector<Match> &parts, std::vector<Match> &found) {
	if (!Usable() || !error.empty()) {
		return true;
	}
	const Time until = Clock::now() + slice;
	const std::vector<Match> ranges = Ranges();
	bool all = true;
	for (const Match &part : parts) {
		const bool counted = finished || (!matches.empty() && matches.back().start >= part.end);
		if (counted || AcrossLines()) {
			for (auto each = std::partition_point(matches.begin(), matches.end(), [&](const Match &match) { return match.end <= part.start; });
					each != matches.end() && each->start < part.end; ++each) {
				found.push_back(*each);
			}
			all = all && counted;
			continue;
		}
		const std::string_view body = Body();
		for (auto range = std::partition_point(ranges.begin(), ranges.end(), [&](const Match &each) { return each.end <= part.start; });
				range != ranges.end() && range->start < part.end; ++range) {
			const auto walk = Walk({ std::max(range->start, LineHead(part.start)), std::min(range->end, LineTail(part.end - 1)) });
			Match match;
			Step step;
			while ((step = walk->Next(body, match, until)) == Step::Found && match.start < part.end) {
				if (match.end > part.start) {
					found.push_back(match);
				}
			}
			all = all && (step == Step::End || step == Step::Found);
		}
	}
	return all;
}

void Finder::Fill(int indicator, const std::vector<Match> &found) const {
	Ask(SCI_SETINDICATORCURRENT, static_cast<size_t>(indicator));
	Ask(SCI_SETINDICATORVALUE, 1);
	size_t done = 0;
	for (size_t i = 0; i < found.size();) {
		Match run = found[i++];
		while (i < found.size() && found[i].start == run.end) {
			run.end = found[i++].end;	// 隣り合うものは、まとめて塗る
		}
		if (run.start < run.end) {
			Ask(SCI_INDICATORCLEARRANGE, done, run.start - done);
			Ask(SCI_INDICATORFILLRANGE, run.start, run.end - run.start);
			done = run.end;
		}
	}
	Ask(SCI_INDICATORCLEARRANGE, done, Ask(SCI_GETLENGTH) - done);
}

void Finder::Paint() try {
	if (!document || !show) {
		return;
	}
	Fill(Document::currentIndicator, current ? std::vector<Match>{ *current } : std::vector<Match>());
	std::vector<Match> parts = Visible();
	std::vector<Match> chosen = !current && Ask(SCI_GETFOCUS) ? Selected({ parts.front().start, parts.back().end }) : std::vector<Match>();
	if (complete && parts == painted && chosen == avoided) {
		return;
	}
	std::vector<Match> found;
	complete = Collect(parts, found);
	if (!complete && AcrossLines() && stage != Stage::Stopped) {
		return;		// 改行をまたぐ式は、数え終えた所しか分からない。それまで前の塗りを残さないと、打つたびに点滅する
	}
	Fill(Document::matchIndicator, found);
	for (const Match &range : chosen) {		// 塗ると、選んだ色が隠れ、選んでいないように見える
		Ask(SCI_INDICATORCLEARRANGE, range.start, range.end - range.start);
	}
	painted = std::move(parts);
	avoided = std::move(chosen);
} catch (const std::bad_alloc &) {
	complete = false;
}

void Finder::Report() {
	Count now;
	if (stage == Stage::Waiting) {
		now = { 0, count.total, count.finished };	// 数え直すまでは、前の件数のまま
	} else if (show && Usable() && error.empty()) {
		now = { 0, matches.size(), finished };
		if (current) {
			const auto found = std::lower_bound(matches.begin(), matches.end(), *current);
			if (found != matches.end() && *found == *current) {
				now.index = static_cast<size_t>(found - matches.begin()) + 1;
			}
		}
	}
	if (now == count && error == reportedError && Scoped() == reportedScope) {
		return;
	}
	count = now;
	reportedError = error;
	reportedScope = Scoped();
	if (onCount) {
		onCount();
	}
}

void Finder::Notify(const SCNotification &notification) {
	if (!document || notification.nmhdr.hwndFrom != document->Window()) {
		if (notification.nmhdr.code == SCN_MODIFIED) {
			others.erase(static_cast<HWND>(notification.nmhdr.hwndFrom));	// 覚えていた位置が、もう合わない
		}
		return;
	}
	switch (notification.nmhdr.code) {
	case SCN_MODIFIED:
		if (notification.modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) {
			walker.reset();
			flat.reset();
			matches.clear();
			finished = false;
			complete = false;
			current.reset();
			seen = { npos, npos };
			if (show && Usable()) {
				stage = Stage::Waiting;
				SetTimer(owner, timer, waiting, nullptr);
			}
			Track(notification);
		} else if (notification.modificationType & SC_MOD_CONTAINER) {
			replaying = false;		// 保存のときに改行をそろえたのを、元に戻した。最後の1歩の知らせは、これになる
		}
		break;
	case SCN_FOCUSIN:
	case SCN_FOCUSOUT:
		Paint();
		break;
	case SCN_UPDATEUI:		// 描く直前に届く。ここで塗れば、一緒に描かれる
		Follow();
		Paint();
		Report();
		break;
	case SCN_PAINTED:
		// 描く途中で折り返しが変わると、塗っていない所が見えることがある
		if (show && complete && Visible() != painted) {
			Paint();
			InvalidateRect(document->Window(), nullptr, FALSE);
		}
		break;
	}
}

// 本文が変わったのに合わせて、選択範囲を直す。元に戻すか、やり直したのが「すべて置換」なら、見え方も戻す
void Finder::Track(const SCNotification &change) {
	const int type = change.modificationType;
	const bool undone = (type & SC_PERFORMED_UNDO) != 0;
	const bool replayed = undone || (type & SC_PERFORMED_REDO) != 0;
	const bool last = (type & SC_LASTSTEPINUNDOREDO) != 0;
	const size_t step = Ask(SCI_GETUNDOCURRENT);
	if (!replayed) {	// この先へやり直すことは、もうない
		notes.scopes.erase(notes.scopes.lower_bound(step), notes.scopes.end());
		std::erase_if(notes.bulks, [&](const Bulk &each) { return each.after >= step; });
	}
	if (Scoped()) {
		// 端にかかる文字が消えると、元に戻しても、ずらすだけでは、外にあった文字まで範囲に入る。
		// 1回分の変更が始まる前の範囲を控えておき、その本文に戻ったら、範囲も戻す
		if (replayed ? !replaying : (type & SC_STARTACTION) != 0) {
			notes.scopes.insert_or_assign(undone ? step + 1 : step - 1, notes.scope);
			while (notes.scopes.size() > 1 && notes.scopes.size() * notes.scope.size() > scopesLimit) {
				notes.scopes.erase(notes.scopes.begin());
			}
		}
		Shift(static_cast<size_t>(change.position), static_cast<size_t>(change.length), (type & SC_MOD_INSERTTEXT) != 0);
		replaying = replayed && !last;
		if (const auto same = notes.scopes.find(step); last && same != notes.scopes.end()) {
			notes.scope = same->second;
		}
	}
	if (last) {
		const auto bulk = std::find_if(notes.bulks.begin(), notes.bulks.end(), [&](const Bulk &each) { return undone ? each.before == step : each.after == step; });
		if (bulk != notes.bulks.end()) {
			Look(undone ? bulk->from : bulk->to);
			if (bulk->settings != settings) {
				current.reset();	// もう、一致ではないか、範囲の外にある
			}
		}
	}
}

// 選択範囲をずらす。端に入れた文字は、範囲に含める。ただし、行を丸ごと選んだ範囲のすぐ後ろに書いたものは、次の行のもの
void Finder::Shift(size_t position, size_t length, bool inserted) {
	std::vector<Match> &scope = notes.scope;
	auto first = std::partition_point(scope.begin(), scope.end(), [&](const Match &range) { return range.end < position; });
	if (inserted && !splicing && first != scope.end() && first->end == position && first->start < position && LineHead(position) == position) {
		++first;
	}
	if (first == scope.end()) {
		return;
	}
	if (inserted) {
		for (auto range = first; range != scope.end(); ++range) {
			range->start += range->start > position ? length : 0;
			range->end += length;
		}
		return;
	}
	const auto moved = [&](size_t at) { return at <= position ? at : std::max(at, position + length) - length; };
	for (auto range = first; range != scope.end(); ++range) {
		*range = { moved(range->start), moved(range->end) };
	}
	// 間が消えた範囲は、つなげる
	auto rest = std::next(first);
	for (; rest != scope.end() && rest->start == first->end; ++rest) {
		first->end = rest->end;
	}
	scope.erase(std::next(first), rest);
}

void Finder::Look(const Sight &sight) {
	seen = origin = sight.selection;
	current = sight.current;
	Ask(SCI_SETSELECTION, seen.caret, seen.anchor);		// 窓は動かさない
	document->SetTop(sight.top, sight.left);
}

LRESULT Finder::Across(size_t position) const {
	return document->Send(SCI_POINTXFROMPOSITION, 0, static_cast<LPARAM>(position));
}

// 折り返さないとき、行が分かれるか、つながると、左右に外れる
void Finder::Slide(Sight &sight, LRESULT across) {
	if (Ask(SCI_GETWRAPMODE) != SC_WRAP_NONE || (sight.left == 0 && LineHead(sight.top) == sight.top)) {
		return;
	}
	RECT client = {};
	GetClientRect(document->Window(), &client);
	const LRESULT edge = -static_cast<LRESULT>(Ask(SCI_TEXTHEIGHT));	// 左端で切れている文字は、見えている
	const LRESULT now = Across(sight.top);
	if (across < edge || (now >= edge && now < client.right)) {
		return;		// 上端の行が短くて、前から外れていたか、まだ見えている
	}
	const LRESULT whole = sight.left + now;		// 横にずらさないときの幅
	sight.left = whole < client.right ? 0 : whole - across;
	document->Send(SCI_SETXOFFSET, static_cast<WPARAM>(sight.left));
}

// 利用者がカーソルを動かしたか、本文が変わっていたら、今の一致を忘れ、そこを Seek の始まりにする
void Finder::Follow() {
	const Selection now = { Ask(SCI_GETANCHOR), Ask(SCI_GETCURRENTPOS) };
	if (now == seen) {
		return;
	}
	seen = now;
	current.reset();
	origin = now;
	if (Ask(SCI_GETSELECTIONS) > 1) {
		origin.anchor = origin.caret = Ask(SCI_GETSELECTIONSTART);
	}
}

// forward なら from か、その後の、最初の一致。違えば、from より前の、最後の一致。
// resume は、from の前までは数え終えているとき。時間が来るか、式が重すぎたら、stopped を立てる
std::optional<Match> Finder::Find(const Match &from, bool forward, Time until, bool &stopped, bool resume) {
	const auto after = std::lower_bound(matches.begin(), matches.end(), from);
	if (!resume && (finished || after != matches.end())) {
		if (forward) {
			return after == matches.end() ? std::nullopt : std::optional(*after);
		}
		return after == matches.begin() ? std::nullopt : std::optional(*std::prev(after));
	}
	const std::string_view body = Body();
	const std::vector<Match> ranges = Ranges();
	Match match;
	Step step;
	if (forward) {
		for (const Match &range : ranges) {
			if (range.end < from.start) {
				continue;
			}
			// 本文の終わりから始めると、最後の行の終わりでの、長さ0の一致が出ない
			const bool direct = resume && from.start < body.size();
			const size_t start = range.start >= from.start ? range.start : direct ? from.start : WalkHead(range, from.start);
			const auto walk = Walk({ start, range.end });
			while ((step = walk->Next(body, match, until)) == Step::Found) {
				if (match >= from) {
					return match;
				}
			}
			if (step != Step::End) {
				stopped = true;
				return std::nullopt;
			}
		}
		return std::nullopt;
	}
	for (auto range = ranges.rbegin(); range != ranges.rend(); ++range) {
		if (range->start > from.start) {
			continue;
		}
		// 行をまとめて、後ろから順に調べる
		size_t end = AcrossLines() ? range->end : std::min(range->end, LineTail(std::min(from.start, range->end)));
		size_t start;
		do {
			start = WalkHead(*range, end - std::min(end, block));
			const auto walk = Walk({ start, end });
			std::optional<Match> last;
			while ((step = walk->Next(body, match, until)) == Step::Found && match < from) {
				last = match;
			}
			if (step == Step::Pause || step == Step::Failed) {
				stopped = true;
				return std::nullopt;
			}
			if (last) {
				return last;
			}
			end = start;
		} while (start > range->start);
	}
	return std::nullopt;
}

// from から探して移る。端まで探したら、反対の端から探す
Finder::Result Finder::Go(const Match &from, bool forward, Time until, int margin) {
	Result result;
	bool stopped = false;
	auto found = Find(from, forward, until, stopped);
	result.moved = Moved::Yes;
	if (!found && !stopped) {
		found = Find(forward ? Match{} : Match{ npos, npos }, forward, until, stopped);
		result.moved = Moved::Wrapped;
	}
	if (!found) {
		return Failure(stopped ? search::TooHeavy() : std::string());
	}
	Select(*found, margin);
	return result;
}

void Finder::Select(const Match &match, int margin) {
	Show({ match.start, match.end }, margin);
	current = match;
	Paint();
	Report();
}

// 選んで見せる。窓の外か、端から margin 行までなら、中ほどへ出す。端に出すと、前後が読めず、お知らせの行に隠れる
void Finder::Show(const Selection &selection, int margin) {
	seen = selection;
	const size_t start = std::min(selection.anchor, selection.caret);
	Ask(SCI_ENSUREVISIBLE, Ask(SCI_LINEFROMPOSITION, start));	// 折り返しの計算を待つ。後から進むと、選んだ所が窓の外へ押し出される
	const auto top = static_cast<int>(Ask(SCI_GETFIRSTVISIBLELINE));
	const auto rows = static_cast<int>(Ask(SCI_LINESONSCREEN));
	Ask(SCI_SETSEL, selection.anchor, selection.caret);
	Ask(SCI_CHOOSECARETX);
	const double y = static_cast<double>(document->Send(SCI_POINTYFROMPOSITION, 0, static_cast<LPARAM>(start)));
	const int row = static_cast<int>(Ask(SCI_GETFIRSTVISIBLELINE)) + static_cast<int>(std::floor(y / static_cast<double>(Ask(SCI_TEXTHEIGHT))));
	margin = std::min(margin, (rows - 1) / 2);
	const bool inside = row >= top + margin && row < top + rows - margin;
	Ask(SCI_SETFIRSTVISIBLELINE, static_cast<size_t>(std::max(inside ? top : row - rows / 2, 0)));
	Ask(SCI_SCROLLRANGE, start, std::max(selection.anchor, selection.caret));
}

Finder::Moved Finder::Seek() try {
	if (!document || !error.empty()) {
		return Moved::No;	// 式を書きかけの間は、動かない
	}
	Follow();
	const size_t start = std::min(origin.anchor, origin.caret);
	// 打つたびに本文が動かないよう、見えていれば動かさない
	const Moved moved = Usable() ? Go({ start, start }, true, Clock::now() + seekTime, 0).moved : Moved::No;
	if (moved == Moved::No && seen != origin) {
		current.reset();
		Show(origin, 0);
		Paint();
		Report();
	}
	return moved;
} catch (const std::bad_alloc &) {
	return Moved::No;
}

Finder::Result Finder::Next(bool forward) try {
	if (!Usable()) {
		return Failure(error);
	}
	Follow();
	Match from;
	if (current) {
		from = forward ? After(*current) : *current;
	} else {
		const Match selection = { Ask(SCI_GETSELECTIONSTART), Ask(SCI_GETSELECTIONEND) };
		// 選択範囲をオンにした直後は、その先頭から探す
		const bool scoped = Scoped() && selection == Match{ notes.scope.front().start, notes.scope.back().end };
		from.start = from.end = forward && !scoped ? selection.end : selection.start;
	}
	const Result result = Go(from, forward, Clock::now() + moveTime);
	origin = seen;
	return result;
} catch (const std::bad_alloc &) {
	return Failure(noMemory);
}

search::Replacement Finder::Read(const std::string &text) const {
	const codec::Eol eol = document->Format().eol;
	return regex ? search::Replacement(text, *regex, eol == codec::Eol::CrLf ? "\r\n" : eol == codec::Eol::Lf ? "\n" : "\r") : search::Replacement(text);
}

// 今の一致を置き換えた後の文字。今の一致が、もう一致しなければ空
std::optional<std::string> Finder::Expand(const search::Replacement &replacement, Time until, bool &stopped) {
	const std::string_view body = Body();
	const std::vector<Match> ranges = Ranges();
	const auto range = std::find_if(ranges.begin(), ranges.end(), [&](const Match &each) { return each.end >= current->end; });
	if (range == ranges.end()) {
		return std::nullopt;
	}
	// たいていは、その場で調べ直せる。式に \K があるときだけ、数え始める所から調べる
	for (const size_t start : { current->start, WalkHead(*range, current->start) }) {
		const auto walk = Walk({ start, range->end });
		Match match;
		Step step;
		while ((step = walk->Next(body, match, until)) == Step::Found && match <= *current) {
			if (match == *current) {
				std::string text;
				replacement.Append(body, walk->Groups(), text);
				return text;
			}
		}
		if (step == Step::Pause || step == Step::Failed) {
			stopped = true;
			return std::nullopt;
		}
	}
	return std::nullopt;
}

// まとめて入れ替える。1回で元に戻せる。changes は、後ろのものから並べる
void Finder::Splice(const std::vector<search::Replaced> &changes) {
	splicing = true;
	Ask(SCI_BEGINUNDOACTION);
	for (const search::Replaced &change : changes) {
		Ask(SCI_SETTARGETRANGE, change.range.start, change.range.end);
		document->Send(SCI_REPLACETARGET, change.text.size(), reinterpret_cast<LPARAM>(change.text.data()));
	}
	Ask(SCI_ENDUNDOACTION);
	splicing = false;
}

Finder::Result Finder::Replace(const std::string &text) try {
	if (!Usable()) {
		return Failure(error);
	}
	if (Ask(SCI_GETREADONLY)) {
		return {};
	}
	const search::Replacement replacement = Read(text);
	if (!replacement.Error().empty()) {
		return Failure(replacement.Error());
	}
	Follow();
	if (!current) {
		return Next(true);
	}
	const Time until = Clock::now() + moveTime;
	const Match old = *current;
	bool stopped = false;
	const auto fresh = Expand(replacement, until, stopped);
	if (!fresh && !stopped) {
		current.reset();
		return Next(true);
	}
	// 次の一致は、入れ替える前の本文で探す。後で探すと、行頭に一致する式などが、同じ所にもう一度入る
	auto found = stopped ? std::nullopt : Find(After(old), true, until, stopped, true);
	if (stopped) {
		return Failure(search::TooHeavy());
	}
	if (*fresh != Body().substr(old.start, old.end - old.start)) {
		Splice({ { 1, old, *fresh, {} } });
	}
	Result result;
	result.replaced = 1;
	const size_t end = old.start + fresh->size();
	if (found) {
		Select({ found->start - old.end + end, found->end - old.end + end });
		result.moved = Moved::Yes;
	} else {
		Show({ end, end }, nearEdge);
		const Result again = Go({}, true, until);
		result.moved = again.moved == Moved::No ? Moved::No : Moved::Wrapped;
		result.error = again.error;
	}
	origin = seen;
	return result;
} catch (const std::bad_alloc &) {
	return Failure(noMemory);
}

Finder::Result Finder::ReplaceAll(const std::string &text) try {
	if (!Usable()) {
		return Failure(error);
	}
	if (Ask(SCI_GETREADONLY)) {
		return {};
	}
	const search::Replacement replacement = Read(text);
	if (!replacement.Error().empty()) {
		return Failure(replacement.Error());
	}
	Follow();
	const std::string_view body = Body();
	const std::vector<Match> ranges = Ranges();
	const Sight from = { Ask(SCI_GETSELECTIONS) > 1 ? Selection{ seen.caret, seen.caret } : seen, current, Ask(SCI_POSITIONFROMPOINT), document->Send(SCI_GETXOFFSET) };
	const LRESULT across = Across(from.top);
	std::vector<size_t> before = { from.selection.anchor, from.selection.caret, from.top };
	std::sort(before.begin(), before.end());
	std::vector<size_t> after = before;
	const auto moved = [&](size_t position) { return after[static_cast<size_t>(std::lower_bound(before.begin(), before.end(), position) - before.begin())]; };

	// 矩形選択なら、間の触っていない所を除き、範囲ごとに入れ替える。まとめて入れ替えると、元に戻したときに、範囲の境目が分からなくなる。
	// 後ろの範囲から順に作れば、それより前の位置は変わらない
	const Time until = Clock::now() + replaceTime;
	std::vector<search::Replaced> changes;
	size_t size = 0;
	Result result;
	for (auto range = ranges.rbegin(); range != ranges.rend(); ++range) {
		search::Replaced replaced = search::ReplaceAll(body, { *range }, [this](Match each) { return Walk(each); }, replacement, after, until);
		if (!replaced.error.empty()) {
			return Failure(replaced.error);
		}
		result.replaced += replaced.count;
		const std::string_view old = body.substr(replaced.range.start, replaced.range.end - replaced.range.start);
		if (replaced.text != old) {
			size += old.size() + replaced.text.size();
			changes.push_back(std::move(replaced));
		}
	}

	if (!changes.empty()) {
		// 入れ替えの途中でメモリーが足りなくなると、本文が壊れる。始める前に、元の本文を控え、多めに取れるかを確かめる
		const std::string original(body);
		const size_t actions = Ask(SCI_GETUNDOACTIONS);
		size_t history = 0;		// 元に戻す履歴も、場所が足りなくなると、全体を取り直す
		for (size_t i = 0; i < actions; i++) {
			history += Ask(SCI_GETUNDOACTIONTEXT, i);
		}
		::operator delete(::operator new(body.size() * 2 + size * 4 + history * 2));
		const bool scoped = Scoped();
		const size_t step = Ask(SCI_GETUNDOCURRENT);
		Ask(SCI_SETSTATUS, SC_STATUS_OK);
		Ask(SCI_CLEARSELECTIONS);	// 残しておくと、矩形選択の行の数だけ、入れ替えが遅くなる
		Splice(changes);
		if (Ask(SCI_GETSTATUS) != SC_STATUS_OK) {
			document->Refill(original);
			notes = {};
			if (scoped) {
				notes.scope = ranges;
			}
			Look(from);
			return Failure(noMemory);
		}
		Sight to = { { moved(from.selection.anchor), moved(from.selection.caret) }, std::nullopt, moved(from.top), from.left };
		Look(to);
		Slide(to, across);
		notes.bulks.push_back({ step, Ask(SCI_GETUNDOCURRENT), settings, from, to });
	}
	return result;
} catch (const std::bad_alloc &) {
	return Failure(noMemory);
}
