// Heattimizer.log writer. Plain Win32 file I/O, one unbuffered WriteFile per
// line: nothing is ever sitting in a buffer when the game crashes.
#pragma once
#include <cstdarg>
#include <cwchar>
#include <windows.h>

namespace ht::log {

enum class Level : int { Trace = 0, Debug = 1, Info = 2, Warn = 3, Error = 4, Off = 5 };

const char* LevelName(Level level);
bool ParseLevel(const wchar_t* text, Level& out);

// Creates/truncates `path`. With `rotate`, the previous log is first moved to
// "<name>.prev<ext>" so a crashing run never destroys the evidence of the one before.
// Returns false (and leaves logging disabled) when the file cannot be written.
bool Open(const wchar_t* path, bool rotate);
// Opens `path` for appending, creating it when absent.
bool OpenAppend(const wchar_t* path);
bool IsOpen();
void Close();

void SetLevel(Level level);
// Also mirrors every line to stdout. Used by the test executables only.
void SetEcho(bool enabled);

void WriteV(Level level, const char* format, va_list args);

void Trace(const char* format, ...);
void Debug(const char* format, ...);
void Info(const char* format, ...);
void Warn(const char* format, ...);
void Error(const char* format, ...);

}  // namespace ht::log
