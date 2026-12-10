#include "Appearance.h"

#include "Storage.h"

#include <QApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>

namespace
{
QString normalize(const QString &mode)
{
    if (mode == Appearance::kLight || mode == Appearance::kDark)
        return mode;
    return Appearance::kAuto;
}

bool isDark(const QPalette &palette)
{
    return palette.color(QPalette::Window).lightness() < 128;
}

/// Neutral palette used when the platform theme ignores the color-scheme
/// request (e.g. an older plasma-integration implementation). Fusion is the
/// base so the palette does not inherit the scheme being overridden.
QPalette fallbackPalette(bool dark)
{
    QStyle *fusion = QStyleFactory::create(QStringLiteral("Fusion"));
    QPalette palette = fusion ? fusion->standardPalette() : QApplication::palette();
    delete fusion;

    const QColor window = dark ? QColor(53, 53, 53) : QColor(239, 240, 241);
    const QColor base = dark ? QColor(42, 42, 42) : QColor(255, 255, 255);
    const QColor button = dark ? QColor(53, 53, 53) : QColor(239, 240, 241);
    const QColor text = dark ? QColor(255, 255, 255) : QColor(0, 0, 0);
    const QColor disabled = dark ? QColor(127, 127, 127) : QColor(128, 128, 128);
    const QColor highlight = dark ? QColor(42, 130, 218) : QColor(48, 140, 198);

    palette.setColor(QPalette::Window, window);
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Base, base);
    palette.setColor(QPalette::AlternateBase, dark ? QColor(66, 66, 66) : QColor(247, 247, 247));
    palette.setColor(QPalette::ToolTipBase, dark ? window : QColor(255, 255, 220));
    palette.setColor(QPalette::ToolTipText, text);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::Button, button);
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::Link, highlight);
    palette.setColor(QPalette::Highlight, highlight);
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, dark ? QColor(160, 160, 160) : QColor(120, 120, 120));

    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Base, dark ? window : base);
    palette.setColor(QPalette::Disabled, QPalette::Button, button);
    return palette;
}
} // namespace

void Appearance::applyStored()
{
    apply(Storage::instance().setting(QStringLiteral("appearance"), kAuto));
}

void Appearance::apply(const QString &requestedMode)
{
    // onSettingsChanged fires for every preference (including each typed font
    // character): a palette change repolishes the whole UI, so only touch it
    // when the mode really changed.
    static QString applied;
    const QString mode = normalize(requestedMode);
    if (applied == mode)
        return;
    applied = mode;

    QStyleHints *hints = QGuiApplication::styleHints();
    if (mode == kAuto) {
        // Back to the system scheme: clearing the application palette restores
        // the platform one and lets it follow later system changes again.
        hints->unsetColorScheme();
        QApplication::setPalette(QPalette());
        return;
    }

    const bool dark = mode == kDark;
    // Drop an earlier fallback first: Qt does not overwrite palette entries set
    // by the application, so the platform could not provide its own palette.
    QApplication::setPalette(QPalette());
    hints->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    // Keep the platform palette when it honored the request (it carries the
    // user's accent colors); otherwise install the neutral fallback.
    if (isDark(QApplication::palette()) != dark)
        QApplication::setPalette(fallbackPalette(dark));
}
