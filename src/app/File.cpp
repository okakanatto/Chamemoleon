#include "File.hpp"

#include <algorithm>

namespace {

// 開いたファイルの中身をすべて入れ替え、ディスクに届くまで待つ
DWORD WriteAll(const File &file, std::string_view bytes) {
	while (!bytes.empty()) {
		DWORD count = 0;
		if (!WriteFile(file.handle, bytes.data(), static_cast<DWORD>(std::min<size_t>(bytes.size(), 1024 * 1024)), &count, nullptr)) {
			return GetLastError();
		}
		if (count == 0) {
			return ERROR_DISK_FULL;
		}
		bytes.remove_prefix(count);
	}
	return SetEndOfFile(file.handle) && FlushFileBuffers(file.handle) ? ERROR_SUCCESS : GetLastError();
}

DWORD Overwrite(const std::wstring &path, std::string_view bytes) {
	const File file(path, GENERIC_WRITE, shareAll, OPEN_EXISTING);
	return file ? WriteAll(file, bytes) : GetLastError();
}

DWORD WriteNew(const std::wstring &path, std::string_view bytes) {
	DWORD error;
	{
		const File file(path, GENERIC_WRITE, 0, CREATE_ALWAYS);	// 先のないリンクなら、リンク先に作る
		if (!file) {
			return GetLastError();
		}
		error = WriteAll(file, bytes);
	}
	if (error) {
		DeleteFileW(path.c_str());
	}
	return error;
}

// まだない名前の一時ファイルを作って書く。作れなければ、path は空。folder は \ で終わる
DWORD WriteTemporary(const std::wstring &folder, std::string_view bytes, std::wstring &path) {
	for (DWORD number = GetTickCount();; number++) {
		path = folder + L"~" + std::to_wstring(number) + L".tmp";
		const File file(path, GENERIC_WRITE, 0, CREATE_NEW);
		if (file) {
			return WriteAll(file, bytes);
		}
		const DWORD error = GetLastError();
		if (error != ERROR_FILE_EXISTS) {
			path.clear();
			return error;
		}
	}
}

}

bool SamePath(const std::wstring &a, const std::wstring &b) {
	return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::wstring ProgramPath() {
	std::wstring path(MAX_PATH, L'\0');
	DWORD length;
	while ((length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()))) == path.size()) {
		path.resize(path.size() * 2);
	}
	path.resize(length);
	return path;
}

std::optional<Stamp> StampOf(const File &file) {
	if (!file) {
		const DWORD error = GetLastError();
		return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? std::optional(Stamp()) : std::nullopt;
	}
	ULARGE_INTEGER time = {};
	LARGE_INTEGER size = {};
	if (!GetFileTime(file.handle, nullptr, nullptr, reinterpret_cast<FILETIME *>(&time)) || !GetFileSizeEx(file.handle, &size)) {
		return std::nullopt;
	}
	return Stamp{ time.QuadPart, static_cast<ULONGLONG>(size.QuadPart) };
}

std::optional<Stamp> StampOf(const std::wstring &path) {
	return StampOf(File(path, FILE_READ_ATTRIBUTES, shareAll, OPEN_EXISTING));
}

std::wstring FinalPath(const File &file) {
	std::wstring path(MAX_PATH, L'\0');
	DWORD length = GetFinalPathNameByHandleW(file.handle, path.data(), static_cast<DWORD>(path.size()), 0);
	if (length > path.size()) {
		path.resize(length);
		length = GetFinalPathNameByHandleW(file.handle, path.data(), length, 0);
	}
	path.resize(length);
	return path;
}

DWORD ReadAll(const File &file, std::string &bytes) {
	LARGE_INTEGER size = {};
	if (!file || !GetFileSizeEx(file.handle, &size)) {
		return GetLastError();
	}
	if (size.QuadPart > MAXLONG) {
		return ERROR_FILE_TOO_LARGE;
	}
	bytes.resize(static_cast<size_t>(size.QuadPart));
	size_t done = 0;
	while (done < bytes.size()) {
		DWORD count = 0;
		if (!ReadFile(file.handle, bytes.data() + done, static_cast<DWORD>(bytes.size() - done), &count, nullptr)) {
			return GetLastError();
		}
		if (count == 0) {
			break;	// 読んでいる間に短くなった
		}
		done += count;
	}
	bytes.resize(done);
	return ERROR_SUCCESS;
}

Stored Store(const std::wstring &path, std::string_view bytes) {
	Stored saved;
	std::wstring target = path;
	{
		// 書き込みを禁じられたファイルを入れ替えないよう、先に開いてみる
		const File file(path, GENERIC_WRITE, shareAll, OPEN_EXISTING);
		if (!file) {
			saved.error = GetLastError();
			if (saved.error == ERROR_FILE_NOT_FOUND) {
				saved.error = WriteNew(path, bytes);
			}
			return saved;
		}
		if (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) {
			target = FinalPath(file);	// リンクそのものは残す
			if (target.empty()) {
				saved.error = GetLastError();
				return saved;
			}
		}
	}

	// 同じフォルダーに新しい中身を書き終えてから、入れ替える。アクセス権や作成日時は、元のものが残る
	std::wstring fresh;
	if (File(target, DELETE, shareAll, OPEN_EXISTING)) {	// 消す権利がなければ、入れ替えも、書いたものの片付けもできない
		saved.error = WriteTemporary(target.substr(0, target.rfind(L'\\') + 1), bytes, fresh);
	}
	if (!fresh.empty()) {
		const std::wstring old = fresh + L"~";
		if (!saved.error && ReplaceFileW(target.c_str(), fresh.c_str(), old.c_str(), 0, nullptr, nullptr)) {
			DeleteFileW(old.c_str());
			return saved;
		}
		if (!saved.error && GetLastError() == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 && !MoveFileExW(old.c_str(), target.c_str(), 0)) {
			saved.error = GetLastError();
			saved.backup = old;
		}
		DeleteFileW(fresh.c_str());
		if (saved.error) {
			return saved;
		}
	}

	// 同じフォルダーに書けないか、入れ替えられない。元の内容を控えてから、直接書き換える
	std::string before;
	saved.error = ReadAll(File(target, GENERIC_READ, shareAll, OPEN_EXISTING), before);
	if (saved.error) {
		return saved;
	}
	wchar_t folder[MAX_PATH + 1];
	std::wstring backup;
	saved.error = GetTempPathW(MAX_PATH + 1, folder) ? WriteTemporary(folder, before, backup) : GetLastError();
	if (!saved.error) {
		saved.error = Overwrite(target, bytes);
		if (saved.error && Overwrite(target, before)) {
			saved.backup = backup;	// 戻せなかった
			return saved;
		}
	}
	if (!backup.empty()) {
		DeleteFileW(backup.c_str());
	}
	return saved;
}
