#pragma once

#include <string>
#include <vector>

namespace spore_mp {

void InitLogger(const char* modulePathHint = nullptr);
void ShutdownLogger();

void LogMsg(const char* fmt, ...);
std::vector<std::string> GetLogSnapshot();

}  // namespace spore_mp
