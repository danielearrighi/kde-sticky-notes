#pragma once

#include <QFileDialog>
#include <QIcon>
#include <QString>

class QPushButton;

/// Formatting utilities and widgets shared between the hub tabs.
namespace UiHelpers
{

/// Shared label shown for a note without a title.
QString untitled();

/// Converts Markdown into a single plain-text line for previews.
QString plainSnippet(const QString &markdown, int maxLen = 90);

/// Compact "hand" cursor button used in cards and bars.
QPushButton *makeCardButton(const QString &text);

/// Colored swatch used as a theme preview (instead of a full background or the
/// hex code): shows the note body color.
QIcon swatchIcon(const QString &hex);

/// Multicolor variant for the "Random" entry, which has no single body color.
QIcon randomSwatchIcon();

/// Icon from the desktop icon theme for the context menus. Breeze provides
/// every name used by the note and tray menus; \a fallback covers themes that
/// name the same action differently (e.g. "edit-copy" for a duplicate). A
/// missing icon simply leaves the entry without one.
QIcon menuIcon(const QString &name, const QString &fallback = QString());

/// Values stored in the "tray_icon" setting.
inline QString trayIconAuto() { return QStringLiteral("auto"); }
inline QString trayIconApp() { return QStringLiteral("app"); }
inline QString trayIconCustom() { return QStringLiteral("custom"); }

/// Icon for the system tray. "auto" is the bundled monochrome glyph tinted
/// with the theme foreground; "app" is the colored application icon; "custom"
/// loads \a path and falls back to "auto" when the file is missing or
/// unreadable.
QIcon trayIcon(const QString &mode, const QString &path);

/// Options to pass to every QFileDialog call. In the AppImage the native KDE
/// dialog is disabled: the bundled KDEPlasmaPlatformTheme6 implements it with
/// KFileWidget, which lists folders through KIO, and linuxdeploy does not
/// deploy the KIO workers (plugins/kf6/kio). The dialog would open, show the
/// sidebar, and list no file at all. The Qt dialog lists the filesystem
/// directly and also keeps the Plasma palette from the same platform theme.
QFileDialog::Options fileDialogOptions();

/// Default date/time format, centralized as a setting for a future i18n.
QString defaultDateFormat();

/// Dates are stored as ISO UTC: we show them in the local timezone.
QString formatWhen(const QString &iso);

} // namespace UiHelpers
