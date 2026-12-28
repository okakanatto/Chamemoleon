#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/KeyName.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

// 窓の場所と大きさ。left と top は画面の画素、width と height は、中身の、96dpiでの値
struct Placement {
	int left = 0;
	int top = 0;
	int width = 0;
	int height = 0;
	bool operator==(const Placement &) const = default;
};

// 覚えておく設定。最前面と、相手から見えるかは、覚えない
struct Settings {
	struct Mode {
		int size = 100;						// 文字サイズ（%）
		int transparency = 0;				// 透明度（%）
		std::optional<Placement> window;	// まだ決まっていなければ空
	};
	std::string font;			// フォントを選ぶ画面での名前。空なら、初めから決まっているもの
	bool wrap = true;
	bool lineNumbers = true;
	bool statusBar = true;
	bool symbols = false;		// 空白と改行の記号
	std::optional<bool> dark;	// 暗い配色にするか。空なら、Windowsの設定に合わせる
	Mode edit;					// 普段の編集
	Mode cue;					// 最前面にしている間
	int speed = 300;			// 文字送りの速さ。1分あたりの文字数
	// 最前面の間は、ほかのアプリを使っていても効くキー
	enum Shortcut : size_t { Play, Slower, Faster, PreviousHeading, NextHeading, Top, Minimize, shortcutCount };
	std::array<Key, shortcutCount> keys = { { { 'S', true, true }, { 'A', true, true }, { 'D', true, true }, { 'W', true, true }, { 'X', true, true }, { 'Q', true, true }, { 'T', true, true } } };

	// 設定ファイルの置き場所。exeと同じフォルダーか、そこに書けなければ、利用者ごとのフォルダー
	static std::wstring Path();
	// 読めない項目と、範囲の外の値は、初めの値のままにする
	static Settings Load(const std::wstring &path);
	// before から変わった項目と、まだないキーだけを書く。読み直してから書くので、ほかの窓が書いたものは残る。書けなければ false
	bool Save(const std::wstring &path, const Settings &before) const;

	// 最近使ったファイル。新しいものから。そのつど読み書きするので、ほかの窓で開いたものも入る
	static std::vector<std::wstring> Recent(const std::wstring &path);
	static void AddRecent(const std::wstring &path, const std::wstring &file);
	static void ClearRecent(const std::wstring &path);
};
