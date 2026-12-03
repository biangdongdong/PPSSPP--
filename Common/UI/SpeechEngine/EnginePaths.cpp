// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "Common/UI/SpeechEngine/EnginePaths.h"
#include "Common/Data/Encoding/Utf8.h"

#include <stdlib.h>
#include <string>

#if defined(_WIN32) && !defined(__MINGW32__)
#include <windows.h>
#endif

namespace SpeechEngine {

namespace {

// Folder names, written as UTF-8 byte escapes so this file stays pure ASCII and
// does not pick up the C4819 code-page warning.
const char *kDebugDirName = "\xE8\xB0\x83\xE8\xAF\x95\xE6\x95\xB0\xE6\x8D\xAE";   // 调试数据
const char *kReaderDirName = "\xE6\x9C\x97\xE8\xAF\xBB\xE6\x95\xB0\xE6\x8D\xAE"; // 朗读数据

}  // namespace

std::string ExeDir() {
#if defined(_WIN32) && !defined(__MINGW32__)
	wchar_t buf[32768];
	DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
	if (n == 0 || n >= (DWORD)(sizeof(buf) / sizeof(buf[0])))
		return std::string();
	std::wstring s(buf, n);
	size_t slash = s.find_last_of(L"\\/");
	if (slash == std::wstring::npos)
		return std::string();
	s.resize(slash);
	return ConvertWStringToUTF8(s);
#else
	return std::string();
#endif
}

std::string DebugPath(const char *name) {
	std::string dir = ExeDir();
	if (dir.empty())
		return std::string(name);
#if defined(_WIN32) && !defined(__MINGW32__)
	std::wstring wdir = ConvertUTF8ToWString(dir + "\\" + kDebugDirName);
	CreateDirectoryW(wdir.c_str(), nullptr);
#endif
	return dir + "\\" + kDebugDirName + "\\" + name;
}

std::string DataPath(const char *name) {
#if defined(_WIN32) && !defined(__MINGW32__)
	// getenv() hands back the ANSI form on Windows, which mangles non-ASCII
	// folders such as a Chinese-named portable directory. Use the wide
	// environment and convert to UTF-8.
	const wchar_t *wdir = _wgetenv(L"PSPOCRDIR");
	if (wdir && *wdir) {
		std::wstring s(wdir);
		if (s.back() != L'\\' && s.back() != L'/')
			s.push_back(L'\\');
		s += ConvertUTF8ToWString(name);
		return ConvertWStringToUTF8(s);
	}
#endif
	const char *dir = getenv("PSPOCRDIR");
	if (dir && *dir) {
		std::string s(dir);
		if (s.back() != '\\' && s.back() != '/')
			s.push_back('\\');
		s += name;
		return s;
	}

	// No PSPOCRDIR: keep the data next to the executable instead of guessing a
	// drive letter, so a package dropped on a C:-only machine still works.
	std::string exe = ExeDir();
	if (!exe.empty()) {
#if defined(_WIN32) && !defined(__MINGW32__)
		std::wstring wdir = ConvertUTF8ToWString(exe + "\\" + kReaderDirName);
		CreateDirectoryW(wdir.c_str(), nullptr);
#endif
		return exe + "\\" + kReaderDirName + "\\" + name;
	}
	return std::string(name);
}

}  // namespace SpeechEngine