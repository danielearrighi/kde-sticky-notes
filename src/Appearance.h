#pragma once

#include <QString>

/// Application appearance (light/dark chrome). Note colors are unaffected:
/// they come from the per-note themes in Themes.
namespace Appearance
{
inline const QString kAuto = QStringLiteral("auto");
inline const QString kLight = QStringLiteral("light");
inline const QString kDark = QStringLiteral("dark");

/// Applies an appearance mode: "auto" follows the system color scheme, "light"
/// and "dark" override it. Unknown values fall back to "auto".
void apply(const QString &mode);

/// Applies the "appearance" setting from Storage.
void applyStored();
} // namespace Appearance
