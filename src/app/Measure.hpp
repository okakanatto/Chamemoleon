#pragma once
#include "MainWindow.hpp"

#include <string>

// 起動の時間、メモリー、止まっている間と文字送り中のCPUの時間を測って、output に書く。
// 窓を出した直後に呼ぶ。1分あまりかかり、終わったら窓を閉じる
void Measure(MainWindow &window, const std::wstring &output);
