#pragma once
#include "core/TextCodec.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Shift_JISとの変換を、Windowsの機能で行う
inline constexpr codec::Cp932 windowsCp932 = {
	[](std::string_view bytes, bool strict, std::u16string &out) {
		out.resize(bytes.size());	// 1バイトが2つ以上になることはない
		const int length = MultiByteToWideChar(932, strict ? MB_ERR_INVALID_CHARS : 0, bytes.data(), static_cast<int>(bytes.size()),
			reinterpret_cast<wchar_t *>(out.data()), static_cast<int>(out.size()));
		out.resize(static_cast<size_t>(length));
		return length > 0 || bytes.empty();
	},
	[](std::u16string_view text, std::string &out) {
		out.resize(text.size() * 2);
		BOOL replaced = FALSE;
		// WC_NO_BEST_FIT_CHARS がないと、é が e に、¥ が \ に、黙って置き換わる
		const int length = WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, reinterpret_cast<const wchar_t *>(text.data()), static_cast<int>(text.size()),
			out.data(), static_cast<int>(out.size()), nullptr, &replaced);
		out.resize(static_cast<size_t>(length));
		return (length > 0 || text.empty()) && !replaced;
	},
};
