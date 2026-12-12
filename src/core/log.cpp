#include "core/log.h"

#include <stdio.h>
#include <string.h>

#include "core/util.h"

namespace ht::log {

namespace {

constexpr size_t kMessageBytes = 2048;

HANDLE g_file = nullptr;
CRITICAL_SECTION g_lock;
bool g_lockInitialised = false;
bool g_echo = false;
Level g_level = Level::Info;

void EnsureLock()
{
    if (!g_lockInitialised) {
        InitializeCriticalSection(&g_lock);
        g_lockInitialised = true;
    }
}

// "Heattimizer.log" -> "Heattimizer.prev.log". Returns false when there is no
// extension or the name does not fit.
bool RotatedName(const wchar_t* path, wchar_t* out, size_t cch)
{
    const wchar_t* name = util::BaseName(path);
    const wchar_t* extension = wcsrchr(name, L'.');
    if (!extension) {
        out[0] = 0;
        return false;
    }
    const size_t stemLength = static_cast<size_t>(extension - path);
    const size_t extensionLength = wcslen(extension);
    const size_t inserted = 5;  // ".prev"
    if (stemLength + inserted + extensionLength + 1 > cch) {
        out[0] = 0;
        return false;
    }
    wmemcpy(out, path, stemLength);
    wmemcpy(out + stemLength, L".prev", inserted);
    wmemcpy(out + stemLength + inserted, extension, extensionLength + 1);
    return true;
}

}  // namespace

const char* LevelName(Level level)
{
    static const char* const kNames[] = {"trace", "debug", "info", "warn", "error", "off"};
    const int index = static_cast<int>(level);
    return kNames[(index >= 0 && index <= 5) ? index : 5];
}

bool ParseLevel(const wchar_t* text, Level& out)
{
    struct Entry { const wchar_t* name; Level level; };
    static const Entry kEntries[] = {
        {L"trace", Level::Trace}, {L"debug", Level::Debug},   {L"info", Level::Info},
        {L"warn", Level::Warn},   {L"warning", Level::Warn},  {L"error", Level::Error},
        {L"off", Level::Off},
    };
    for (const Entry& entry : kEntries) {
        if (util::EqualsI(text, entry.name)) {
            out = entry.level;
            return true;
        }
    }
    return false;
}

bool Open(const wchar_t* path, bool rotate)
{
    Close();
    if (rotate) {
        wchar_t previous[util::kPathCch];
        if (RotatedName(path, previous, util::kPathCch)) {
            MoveFileExW(path, previous, MOVEFILE_REPLACE_EXISTING);
        }
    }
    g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    EnsureLock();
    return IsOpen();
}

bool OpenAppend(const wchar_t* path)
{
    Close();
    g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (IsOpen()) {
        LARGE_INTEGER end = {};
        SetFilePointerEx(g_file, end, nullptr, FILE_END);
    }
    EnsureLock();
    return IsOpen();
}

bool IsOpen()
{
    return g_file != nullptr && g_file != INVALID_HANDLE_VALUE;
}

void Close()
{
    if (IsOpen()) {
        CloseHandle(g_file);
    }
    g_file = nullptr;
}

void SetLevel(Level level)
{
    g_level = level;
}

void SetEcho(bool enabled)
{
    g_echo = enabled;
}

void WriteV(Level level, const char* format, va_list args)
{
    if (level < g_level) {
        return;
    }

    char message[kMessageBytes];
    const int written = vsnprintf(message, sizeof message, format, args);
    size_t length = written < 0 ? 0 : static_cast<size_t>(written);
    if (length >= sizeof message) {
        length = sizeof message - 1;
        // Truncation must not split a UTF-8 sequence: back over continuation
        // bytes, then over the lead byte they belonged to.
        while (length > 0 && (static_cast<unsigned char>(message[length - 1]) & 0xC0) == 0x80) {
            --length;
        }
        if (length > 0 && (static_cast<unsigned char>(message[length - 1]) & 0x80) != 0) {
            --length;
        }
    }
    while (length > 0 && (message[length - 1] == '\n' || message[length - 1] == '\r')) {
        message[--length] = 0;
    }

    SYSTEMTIME now = {};
    GetLocalTime(&now);
    char line[kMessageBytes + 64];
    const int lineLength = snprintf(line, sizeof line, "%02u:%02u:%02u.%03u [%s] %.*s\r\n",
        now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, LevelName(level),
        static_cast<int>(length), message);
    if (lineLength <= 0) {
        return;
    }

    if (g_echo) {
        fwrite(line, 1, static_cast<size_t>(lineLength) - 2, stdout);  // without the CRLF
        fwrite("\n", 1, 1, stdout);
        fflush(stdout);
    }
    if (!IsOpen()) {
        return;
    }

    EnsureLock();
    EnterCriticalSection(&g_lock);
    DWORD writtenBytes = 0;
    WriteFile(g_file, line, static_cast<DWORD>(lineLength), &writtenBytes, nullptr);
    LeaveCriticalSection(&g_lock);
}

void Trace(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    WriteV(Level::Trace, format, args);
    va_end(args);
}

void Debug(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    WriteV(Level::Debug, format, args);
    va_end(args);
}

void Info(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    WriteV(Level::Info, format, args);
    va_end(args);
}

void Warn(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    WriteV(Level::Warn, format, args);
    va_end(args);
}

void Error(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    WriteV(Level::Error, format, args);
    va_end(args);
}

}  // namespace ht::log
