#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "core/Ini.hpp"

TEST_CASE("項目を読む") {
	const Ini ini("\xEF\xBB\xBF; 注釈\r\n[view]\r\n font = BIZ UDゴシック \r\nwrap=1\n\n[edit]\nsize=100\nsize=200\nempty=\n==\n");
	CHECK(ini.Find("view", "font") == "BIZ UDゴシック");
	CHECK(ini.Find("view", "wrap") == "1");
	CHECK(ini.Find("edit", "size") == "100");		// 同じ項目が2つあれば、先のもの
	CHECK(ini.Find("edit", "empty") == "");
	CHECK_FALSE(ini.Find("edit", "wrap"));			// ほかのまとまりのもの
	CHECK_FALSE(ini.Find("cue", "size"));
	CHECK_FALSE(ini.Find("", "view"));
	CHECK_FALSE(Ini().Find("view", "font"));
}

TEST_CASE("書き換えても、知らない項目、注釈、並びは残る") {
	Ini ini("; 注釈\n[view]\nfont=A\nunknown=x\n\n[other]\nsize=1\n");
	ini.Set("view", "font", "游ゴシック Medium");
	ini.Set("view", "wrap", "0");
	ini.Set("cue", "size", "130");
	ini.Set("cue", "speed", "300");
	CHECK(ini.Text() == "; 注釈\r\n[view]\r\nfont=游ゴシック Medium\r\nunknown=x\r\nwrap=0\r\n\r\n[other]\r\nsize=1\r\n[cue]\r\nsize=130\r\nspeed=300\r\n");
	CHECK(Ini(ini.Text()).Text() == ini.Text());
}

TEST_CASE("壊れた中身でも、読めるところだけ読む") {
	Ini ini("size=1\n[edit\n]view[\n[]\n=\n[ edit ]\n\tsize\t=\t2\t\n[edit]\nsize=3");
	CHECK(ini.Find("edit", "size") == "2");
	ini.Set("edit", "size", "4");
	CHECK(ini.Find("edit", "size") == "4");
	Ini zero(std::string_view("\0\n[edit]\nsi\0ze=5\nsize=6", 23));
	CHECK(zero.Find("edit", "size") == "6");
}
