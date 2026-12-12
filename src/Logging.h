#pragma once

#include <QString>

/// Minimal file logging: mirrors Qt messages to stderr and appends them to a
/// rotated log file, and records a backtrace when the app crashes. Deliberately
/// small: no categories, no log level configuration.
namespace Logging
{
/// Creates the log directory, rotates an oversized file and installs the
/// message/crash handlers. Call once, after the QApplication is constructed.
void install();

/// Path of the active log file (empty before install()).
QString filePath();
} // namespace Logging
