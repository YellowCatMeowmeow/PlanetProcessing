#pragma once

#include "native_paths.h"
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <cstdio>
#endif

namespace sms {

inline bool commitNewFile(const std::filesystem::path& staged, const std::filesystem::path& destination) {
#ifdef _WIN32
    return MoveFileExW(staged.c_str(), destination.c_str(), 0) != 0;
#elif defined(__APPLE__)
    return ::renamex_np(staged.c_str(), destination.c_str(), RENAME_EXCL) == 0;
#else
    return QFile::rename(pp::fileName(staged), pp::fileName(destination));
#endif
}

}
