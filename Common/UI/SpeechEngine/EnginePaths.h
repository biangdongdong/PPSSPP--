// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// Where the reading engine and the debug helpers keep their files.
//
// Nothing here may depend on a fixed drive letter: the package is meant to be
// copied to any folder, including Chinese-named ones on a machine with only a
// C: drive. Everything resolves against the executable's own directory.
//
// Two spellings are used:
//   - reader data folder ("朗读数据"), normally also exported by the external
//     reader as PSPOCRDIR; if that variable is set it wins.
//   - debug folder ("调试数据"), for the probe / virtual pad logs and command
//     files that used to live in E:\.

#pragma once

#include <string>

namespace SpeechEngine {

// Resolves a bare file name inside the reader data folder.
std::string DataPath(const char *name);

// Directory holding the running executable, UTF-8, no trailing separator.
// Empty when it cannot be determined.
std::string ExeDir();

// Resolves a bare file name inside "<exe dir>\调试数据", creating that folder on
// first use. Falls back to a bare relative name if the executable directory is
// unknown, so a log write can never take the whole process down.
std::string DebugPath(const char *name);

}  // namespace SpeechEngine