#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

inline constexpr DWORD shareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// 開いたファイル。消えると閉じる
class File {
public:
	File(const std::wstring &path, DWORD access, DWORD share, DWORD disposition)
		: handle(CreateFileW(path.c_str(), access, share, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
	~File() {
		if (*this) {
			CloseHandle(handle);
		}
	}
	File(const File &) = delete;
	File &operator=(const File &) = delete;
	explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }

	const HANDLE handle;
};

bool SamePath(const std::wstring &a, const std::wstring &b);	// 大文字と小文字は区別しない
std::wstring ProgramPath();		// このexeの場所

// ある間は、同じ名前のものを作ったほかのプロセスを待たせる。長く止まっているものは、待たずに進む
class Exclusive {
public:
	explicit Exclusive(const wchar_t *name) : mutex(CreateMutexW(nullptr, FALSE, name)) { WaitForSingleObject(mutex, 5000); }
	~Exclusive() {
		ReleaseMutex(mutex);
		CloseHandle(mutex);
	}
	Exclusive(const Exclusive &) = delete;
	Exclusive &operator=(const Exclusive &) = delete;

private:
	const HANDLE mutex;
};

// ファイルの更新日時と大きさ。ほかのソフトが変えたかを見分ける。ファイルがなければ、どちらも0
struct Stamp {
	ULONGLONG time = 0;
	ULONGLONG size = 0;
	bool operator==(const Stamp &) const = default;
};
std::optional<Stamp> StampOf(const File &file);		// 開いた直後に呼ぶ。あるかどうかも分からなければ、空
std::optional<Stamp> StampOf(const std::wstring &path);

// リンクをたどった、本当の場所
std::wstring FinalPath(const File &file);

// 失敗は、Windowsのエラー番号で返す。開けなかったときも、その理由を返す
DWORD ReadAll(const File &file, std::string &bytes);

struct Stored {
	DWORD error = ERROR_SUCCESS;
	std::wstring backup;	// 元のファイルを書き換える途中で失敗し、戻せなかったとき、元の内容を残した場所
};
// ファイルの中身を入れ替える。まだなければ作る。失敗しても、元の内容は、元のファイルか backup に残る
Stored Store(const std::wstring &path, std::string_view bytes);
