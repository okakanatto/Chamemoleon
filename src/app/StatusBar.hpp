#pragma once
#include "Paint.hpp"

#include <vector>

class StatusBar : public Part {
public:
	static constexpr int height = 24;	// 96dpiでの値

	StatusBar(HWND parent, const Painter &painter);
	using Part::Place;
	// 左から順に出し、幅が足りなければ右から省く。name は空なら出さない。変わらなければ描き直さない
	void Set(std::wstring name, std::vector<std::wstring> items);

private:
	void Draw(Canvas &canvas) override;

	std::wstring name;
	std::vector<std::wstring> items;
};
