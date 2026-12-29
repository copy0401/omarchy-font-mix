#pragma once

#include <QtGlobal>

// Bounds for helper processes started by the window and the command line.
// They keep a misbehaving fc-list or mixer from growing memory without limit
// or leaving the caller waiting forever.
namespace ProcessLimits {
inline constexpr qsizetype catalogOutput = 16 * 1024 * 1024;
inline constexpr qsizetype catalogError = 64 * 1024;
inline constexpr int catalogTimeoutMs = 60 * 1000;
inline constexpr qsizetype mixerOutput = 1024 * 1024;
inline constexpr qsizetype mixerError = 256 * 1024;
inline constexpr int mixerTimeoutMs = 10 * 60 * 1000;
} // namespace ProcessLimits
