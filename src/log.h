#pragma once
#include <filesystem>

namespace logx {
void Init(const std::filesystem::path& file);
void Write(const char* fmt, ...);
}

#define LOG(...) ::logx::Write(__VA_ARGS__)
