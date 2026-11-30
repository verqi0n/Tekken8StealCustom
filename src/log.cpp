#include "log.h"

#include <cstdarg>
#include <cstdio>
#include <share.h>
#include <mutex>
#include <windows.h>

namespace logx {
namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
}  // namespace

void Init(const std::filesystem::path& file) {
    std::lock_guard lock(g_mutex);
    if (g_file) return;
    // Shared read access so the log can be opened while the game is running.
    g_file = _wfsopen(file.c_str(), L"w", _SH_DENYWR);
}

void Write(const char* fmt, ...) {
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    SYSTEMTIME t;
    GetLocalTime(&t);
    std::lock_guard lock(g_mutex);
    if (!g_file) return;
    fprintf(g_file, "[%02d:%02d:%02d.%03d] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
    fflush(g_file);
}
}  // namespace logx
