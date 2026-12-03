#include "core/log.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>

namespace spore_mp {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;
std::deque<std::string> g_logRing;
constexpr size_t kMaxLogLines = 256;
}  // namespace

void InitLogger(const char* modulePathHint) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        return;
    }

    char dirBuf[MAX_PATH] = {};
    if (modulePathHint && modulePathHint[0]) {
        strncpy(dirBuf, modulePathHint, MAX_PATH - 1);
    } else {
        GetModuleFileNameA(nullptr, dirBuf, MAX_PATH);
    }

    // Strip filename -> directory
    char* slash = strrchr(dirBuf, '\\');
    if (slash) {
        *slash = '\0';
    } else {
        strcpy(dirBuf, ".");
    }

    // Put logs in <dir>/logs or <parent>/logs if running from build/
    std::string logDir = std::string(dirBuf) + "\\logs";
    CreateDirectoryA(logDir.c_str(), nullptr);

    char fileBuf[MAX_PATH] = {};
    snprintf(fileBuf, sizeof(fileBuf), "%s\\spore_mp_%lu.log", logDir.c_str(),
             static_cast<unsigned long>(GetCurrentProcessId()));
    g_logFile = fopen(fileBuf, "a");
}

void ShutdownLogger() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        fflush(g_logFile);
        fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void LogMsg(const char* fmt, ...) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    char msg[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    char line[1100];
    snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] %s",
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);

    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        fprintf(g_logFile, "%s\n", line);
        fflush(g_logFile);
    }
    OutputDebugStringA(line);
    OutputDebugStringA("\n");

    g_logRing.emplace_back(line);
    if (g_logRing.size() > kMaxLogLines) {
        g_logRing.pop_front();
    }
}

std::vector<std::string> GetLogSnapshot() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    return {g_logRing.begin(), g_logRing.end()};
}

}  // namespace spore_mp
