#pragma once

// mkw100-server's stand-in for the runtime's runtime_log.h (runtime/include), which needs the
// emulator's memory.h: only RT_LOGF, which the lobby and relay sources use, each line with the date
// and time, on stderr and in the --log file. One write a line, so the rooms' threads don't mix their
// lines.

#include <cstdarg>
#include <cstdio>
#include <ctime>

// The --log file (main.cpp), or none.
inline std::FILE*& MkwServerLogFile() {
    static std::FILE* file = nullptr;
    return file;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
inline void MkwServerLog(const char* format, ...) {
    char line[1024];
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    size_t used = std::strftime(line, sizeof(line), "%Y-%m-%d %H:%M:%S ", &local);
    va_list args;
    va_start(args, format);
    const int written = std::vsnprintf(line + used, sizeof(line) - used, format, args);
    va_end(args);
    if (written > 0) used += size_t(written) < sizeof(line) - used ? size_t(written) : sizeof(line) - used - 1;
    std::fwrite(line, 1, used, stderr);
    std::fflush(stderr);
    if (std::FILE* file = MkwServerLogFile()) {
        std::fwrite(line, 1, used, file);
        std::fflush(file);
    }
}

#define RT_LOGF(tag, ...) MkwServerLog("[" tag "] " __VA_ARGS__)
