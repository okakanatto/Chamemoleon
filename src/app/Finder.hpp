#pragma once
#include "Document.hpp"
#include "core/Search.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// 今の本文での検索と置換。一致を塗り、数え、移り、置き換える。画面の部品は知らない。
// 正規表現でない検索は、Scintillaの検索を使う
class Finder {
public:
	static constexpr UINT_PTR timer = 0x46;			// 数える間と、本文が変わった直後だけ動かす
	static constexpr size_t countLimit = 1'000'000;	// これより多ければ、数えるのをやめる

	struct Query {
		std::string text;		// 空なら、何も探さない
		bool matchCase = false;
		bool word = false;
		bool regex = false;
		bool operator==(const Query &) const = default;
	};
	struct Count {				// 本文が変わった後は、数え直すまでの0.1秒ほど、前の件数のまま
		size_t index = 0;		// 今いる一致の番号。1から。一致の上にいないか、まだ分からなければ0
		size_t total = 0;		// ここまでに見つけた数
		bool finished = true;	// 最後まで数えた。false なら、数えている途中か、countLimit で止めた
		bool operator==(const Count &) const = default;
	};
	enum class Moved { No, Yes, Wrapped };	// 見つからない、移った、端まで探して反対の端へ戻った
	struct Result {
		Moved moved = Moved::No;
		int replaced = 0;		// 置き換えた件数
		std::string error;		// 空でなければ失敗。そのまま画面に出す
	};

	explicit Finder(HWND owner);		// 時計の持ち主。owner に届いた WM_TIMER のうち、timer のものを Tick へ渡す
	~Finder();
	Finder(const Finder &) = delete;
	Finder &operator=(const Finder &) = delete;

	// 相手の本文を替える。前の本文の塗りは消す。空なら、何もしない状態になる。相手を消す前に呼ぶ。
	// 選択範囲は、本文ごとに覚えていて、戻ってきたら元に戻す。同じ本文を渡すと外す。
	// show が false なら、塗らず、数えない（帯を閉じたまま、次を検索するとき）。どの本文の選択範囲も外す
	void Attach(Document *document, bool show);
	void SetQuery(const Query &query);				// 数え直す。同じなら何もしない
	const std::string &Error() const;				// 式の誤り。空なら使える
	Count Current() const;
	bool OnMatch();									// 今の一致を選んでいる。利用者が選び直していれば false

	bool SetScope(bool on);		// 今選んでいる所だけを対象にする。矩形選択なら、行ごとの範囲にする。選んでいないか、選んでいるのが今の一致なら、オンにせず false。返すのは、いつも Scoped() と同じ
	bool Scoped() const { return !notes.scope.empty(); }

	// 入力の途中で使う。最後に自分で動いた所から後ろの、最初の一致へ移る。後ろになければ先頭から探し、1つもなければ、その所へ戻る
	Moved Seek();
	Result Next(bool forward);
	Result Replace(const std::string &text);		// 今の一致を置き換え、次へ移る。一致の上にいなければ、移るだけ
	// 1回で元に戻せる。元に戻すと、見ていた所と選んでいた所も戻る。途中で止めたら、本文は変えない。一致へは移らず、moved はいつも No
	Result ReplaceAll(const std::string &text);

	void Notify(const SCNotification &notification);	// 今の本文からの知らせ。Document::Notify の後に渡す
	void Tick();

	std::function<void()> onCount;		// Current() か Error() か Scoped() が変わった

private:
	using Match = search::Match;
	using Time = search::Clock::time_point;
	static constexpr int nearEdge = 2;		// 窓の上下の端から、この行数までは、見えていても中ほどへ出す
	enum class Stage { Stopped, Waiting, Counting };	// 時計は止まっている、本文が変わった後の間を置いている、数えている
	struct Selection {
		size_t anchor = 0;
		size_t caret = 0;
		bool operator==(const Selection &) const = default;
	};
	struct Sight {					// 見え方
		Selection selection;
		std::optional<Match> current;
		size_t top = 0;				// 窓の左上の文字
		LRESULT left = 0;			// 横にずらした幅。画素
	};
	struct Bulk {					// 「すべて置換」を1回した記録
		size_t before = 0;			// する前の、元に戻す履歴の番号
		size_t after = 0;
		size_t settings = 0;		// したときの Finder::settings
		Sight from;
		Sight to;
	};
	// 本文ごとに覚えておくもの
	struct Notes {
		std::vector<Match> scope;						// 選択範囲。空なら、本文全体
		std::map<size_t, std::vector<Match>> scopes;	// 元に戻す履歴の番号ごとの、そのときの選択範囲
		std::vector<Bulk> bulks;
	};

	size_t Ask(UINT message, size_t first = 0, size_t second = 0) const;	// 位置や行を渡し、受け取る
	bool Usable() const;			// 相手と、探せる言葉がある
	bool AcrossLines() const;		// 改行をまたぐ式
	std::string_view Body();		// 改行をまたぐ式なら、写しも用意する
	std::vector<Match> Ranges() const;
	std::vector<Match> Selected(const Match &within) const;		// within にかかる、選んでいる所。矩形選択なら、行ごと
	size_t LineHead(size_t position) const;
	size_t LineTail(size_t position) const;		// 改行の後ろ
	size_t WalkHead(const Match &range, size_t position) const;		// position の一致を探すとき、数え始める所
	std::unique_ptr<search::Walker> Walk(const Match &range) const;

	void Restart();					// 初めから数え直し、塗り直す
	void Stop();
	void Advance();					// 少しだけ数える
	std::vector<Match> Visible() const;
	bool Collect(const std::vector<Match> &parts, std::vector<Match> &found);
	void Fill(int indicator, const std::vector<Match> &found) const;	// found だけが塗られた状態にする
	void Paint();
	void Report();

	void Follow();
	void Track(const SCNotification &change);
	void Shift(size_t position, size_t length, bool inserted);
	void Look(const Sight &sight);
	LRESULT Across(size_t position) const;		// 窓の左端から、その文字までの幅。画素。左に外れていれば負
	void Slide(Sight &sight, LRESULT across);	// 左上の文字が、across の所から左右に外れていれば、横にずらし直す
	std::optional<Match> Find(const Match &from, bool forward, Time until, bool &stopped, bool resume = false);
	Result Go(const Match &from, bool forward, Time until, int margin = nearEdge);
	void Select(const Match &match, int margin = nearEdge);
	void Show(const Selection &selection, int margin);
	search::Replacement Read(const std::string &text) const;
	std::optional<std::string> Expand(const search::Replacement &replacement, Time until, bool &stopped);
	void Splice(const std::vector<search::Replaced> &changes);

	const HWND owner;
	Document *document = nullptr;
	bool show = false;
	Query query;
	std::unique_ptr<search::Regex> regex;		// 正規表現でなければ空
	std::string error;
	size_t settings = 0;						// 言葉、条件、選択範囲を変えた回数
	Notes notes;
	std::map<HWND, Notes> others;				// 今の相手でない本文のもの
	bool splicing = false;						// 自分で本文を入れ替えている
	bool replaying = false;						// 何歩かの「元に戻す」か「やり直し」の途中

	std::optional<Match> current;				// 今の一致
	Selection seen;								// 最後に見たか、自分で動かした、選択の状態
	Selection origin;							// Seek の始まり

	Stage stage = Stage::Stopped;
	std::unique_ptr<search::Flat> flat;
	std::unique_ptr<search::Walker> walker;		// 数えている途中。flat より先に消す
	size_t next = 0;							// walker がなければ、次に数える範囲の番号
	std::chrono::duration<double> spent{};		// 数えるのに使った時間
	std::vector<Match> matches;					// ここまでに見つけた一致
	bool finished = false;						// matches がすべて

	std::vector<Match> painted;					// 塗ってある範囲
	std::vector<Match> avoided;					// その中で、利用者が選んでいるので、塗らなかった所
	bool complete = false;						// painted の中の一致を、すべて塗った

	Count count;								// 最後に知らせた状態
	std::string reportedError;
	bool reportedScope = false;
};
