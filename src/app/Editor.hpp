#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <string_view>

// 本文と入力欄に使う、Scintillaの窓に共通の設定

// Scintillaの文字はUTF-8、Windowsの文字はUTF-16
std::string Utf8(std::wstring_view text);
std::wstring Wide(std::string_view text);

// 本文のフォント。名前は、DirectWriteの系列名
struct BodyFont {
	std::string family = "MS Gothic";
	int weight = 400;
	bool operator==(const BodyFont &) const = default;
};
// face は、フォントを選ぶ画面での名前。「游ゴシック Medium」のように、太さを含むことがある。空か、なければ、BIZ UDゴシックなどにする
BodyFont FindFont(const std::string &face);

// 窓を作った直後に呼ぶ。変換中の文字を中に描かせ、標準のメニューと、使わないキーを止める
void SetUpEditor(HWND hwnd);
void ColorEditor(HWND hwnd);		// 選んだ所、カーソル、スクロールバーの色を、今の配色にする
// 元の窓手続きを呼ぶ。変換の候補の一覧は、標準のものの代わりに、本体の Candidates に出す
LRESULT CallEditor(WNDPROC original, HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

// 変換中の文字を確定する。変換しているのがこの窓だと、確かめてから呼ぶ
void SettleEditor(HWND hwnd);
