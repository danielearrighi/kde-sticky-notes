#include "SettingsTab.h"

#include "Appearance.h"
#include "I18n.h"
#include "Storage.h"
#include "Themes.h"
#include "UiHelpers.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QTextOption>
#include <QVBoxLayout>

namespace
{
/// Folder the backup dialogs start in: Documents, falling back to Home.
QString backupStartDir()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (dir.isEmpty())
        dir = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
    return dir;
}

/// Sample font for a picker row: the family itself, at the list font size.
QFont previewFont(const QFont &base, const QString &family)
{
    QFont font = base;
    font.setFamily(family);
    return font;
}

/// Smallest width at which \a text wraps into at most \a lines lines at word
/// boundaries. Used to force a single long form label onto two lines without a
/// pixel value that fits only one translation and clips the others.
int widthForLines(const QFont &font, const QString &text, int lines)
{
    const int natural = QFontMetrics(font).horizontalAdvance(text);
    for (int width = 1; width < natural; ++width) {
        QTextLayout layout(text, font);
        QTextOption option;
        option.setWrapMode(QTextOption::WordWrap);
        layout.setTextOption(option);
        layout.beginLayout();
        int count = 0;
        for (QTextLine line = layout.createLine(); line.isValid();
             line = layout.createLine()) {
            line.setLineWidth(width);
            ++count;
        }
        layout.endLayout();
        if (count <= lines)
            return width;
    }
    return natural;
}

/// Draws a font picker row as "family name" (UI font, left) plus a short
/// sample rendered in that family (right). Rendering the name itself in the
/// family would make symbol/dingbat fonts unreadable.
class FontPreviewDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        const QFont font = previewFont(option.font,
                                       index.data(Qt::DisplayRole).toString());
        // Script fonts can be taller than the UI font: keep the sample from
        // being clipped vertically.
        size.setHeight(qMax(size.height(), QFontMetrics(font).height() + 2));
        return size;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const QString family = index.data(Qt::DisplayRole).toString();
        if (family.isEmpty()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QString name = opt.text;
        opt.text.clear();

        QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const QPalette::ColorRole role = opt.state & QStyle::State_Selected
                                             ? QPalette::HighlightedText
                                             : QPalette::Text;
        const QColor color = opt.palette.color(role);
        const QRect content = opt.rect.adjusted(6, 0, -6, 0);

        const QString sample = QStringLiteral("Aa Bb Cc 0123");
        const QFont sampleFont = previewFont(opt.font, family);
        const QFontMetrics sampleMetrics(sampleFont);
        const int sampleWidth = qMin(sampleMetrics.horizontalAdvance(sample),
                                     content.width() / 2);
        const QRect sampleRect(content.right() - sampleWidth + 1, content.top(),
                               sampleWidth, content.height());

        painter->save();
        painter->setFont(sampleFont);
        painter->setPen(color);
        painter->drawText(sampleRect, Qt::AlignVCenter | Qt::AlignRight,
                          sampleMetrics.elidedText(sample, Qt::ElideRight,
                                                   sampleRect.width()));
        painter->restore();

        const int nameWidth = qMax(0, sampleRect.left() - content.left() - 8);
        painter->save();
        painter->setFont(opt.font);
        painter->setPen(color);
        painter->drawText(QRect(content.left(), content.top(), nameWidth, content.height()),
                          Qt::AlignVCenter | Qt::AlignLeft,
                          opt.fontMetrics.elidedText(name, Qt::ElideRight, nameWidth));
        painter->restore();
    }
};

/// QComboBox whose popup is twice as wide as the closed combo: each row shows
/// the family name plus a font sample, so the preview needs the extra room.
class FontComboBox : public QComboBox
{
public:
    using QComboBox::QComboBox;

    void showPopup() override
    {
        // Size the popup before Qt shows it: setting the width afterwards can
        // leave the item rows wider than the popup frame. Clamp to the screen
        // so a very wide hub does not push the popup off-screen.
        const int screenWidth = screen() ? screen()->availableGeometry().width()
                                         : width() * 2;
        const int wanted = qMin(width() * 2, qMax(width(), screenWidth - 40));
        view()->setMinimumWidth(wanted);
        QComboBox::showPopup();
        // Do not let the popup width leak into the combo's size hint: that
        // would widen the whole settings form.
        view()->setMinimumWidth(0);
    }
};
} // namespace

SettingsTab::SettingsTab(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
}

void SettingsTab::buildUi()
{
    // The settings form is tall: its minimum height would become the hub
    // window's minimum and prevent shrinking it vertically. The form therefore
    // lives inside a scroll area whose viewport can go down to a threshold;
    // below that the content scrolls instead of forcing a taller window.
    constexpr int kMinViewportHeight = 420;

    auto *content = new QWidget;
    auto *root = new QVBoxLayout(content);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(12);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumHeight(kMinViewportHeight);
    scroll->setWidget(content);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(scroll);

    // --- general preferences ---
    auto *general = new QGroupBox(I18n::t(QStringLiteral("settings.title")));
    auto *form = new QFormLayout(general);

    // Language row: combo + "Restart now" (changes apply at the next start), with
    // a small hint below.
    m_language = new QComboBox;
    m_restart = new QPushButton(I18n::t(QStringLiteral("settings.restart_now")));
    m_languageHint = new QLabel(I18n::t(QStringLiteral("settings.applies_next_start")));
    m_languageHint->setEnabled(false);
    {
        QFont hintFont = m_languageHint->font();
        hintFont.setItalic(true);
        m_languageHint->setFont(hintFont);
    }
    auto *langRow = new QHBoxLayout;
    langRow->setContentsMargins(0, 0, 0, 0);
    langRow->addWidget(m_language);
    langRow->addWidget(m_restart);
    langRow->addStretch();
    auto *langCol = new QVBoxLayout;
    langCol->setContentsMargins(0, 0, 0, 0);
    langCol->setSpacing(2);
    langCol->addLayout(langRow);
    langCol->addWidget(m_languageHint);
    form->addRow(I18n::t(QStringLiteral("settings.language")), langCol);

    // App chrome only: "auto" follows the system color scheme, light/dark
    // override it. Note colors stay in the per-note theme editor below.
    m_appearance = new QComboBox;
    m_appearance->addItem(I18n::t(QStringLiteral("settings.appearance_auto")), Appearance::kAuto);
    m_appearance->addItem(I18n::t(QStringLiteral("settings.appearance_light")), Appearance::kLight);
    m_appearance->addItem(I18n::t(QStringLiteral("settings.appearance_dark")), Appearance::kDark);
    form->addRow(I18n::t(QStringLiteral("settings.appearance")), m_appearance);

    m_defaultTheme = new QComboBox;
    m_defaultLayer = new QComboBox;
    m_defaultLayer->addItem(I18n::t(QStringLiteral("settings.layer_top")), QStringLiteral("top"));
    m_defaultLayer->addItem(I18n::t(QStringLiteral("settings.layer_bottom")), QStringLiteral("bottom"));

    m_defaultWidth = new QSpinBox;
    m_defaultWidth->setRange(120, 2000);
    m_defaultWidth->setSuffix(QStringLiteral(" px"));
    m_defaultHeight = new QSpinBox;
    m_defaultHeight->setRange(100, 2000);
    m_defaultHeight->setSuffix(QStringLiteral(" px"));

    m_fontFamily = new FontComboBox;
    m_fontFamily->setEditable(true);
    m_fontFamily->setItemDelegate(new FontPreviewDelegate(m_fontFamily));
    for (const QString &f : {QStringLiteral("DejaVu Sans"), QStringLiteral("Noto Sans"),
                             QStringLiteral("Ubuntu"), QStringLiteral("Comic Sans MS"),
                             QStringLiteral("Monospace"), QStringLiteral("URW Chancery L")})
        m_fontFamily->addItem(f);
    m_fontSize = new QSpinBox;
    m_fontSize->setRange(7, 28);

    m_autostart = new QCheckBox(I18n::t(QStringLiteral("settings.autostart")));
    m_confirmDelete = new QCheckBox(I18n::t(QStringLiteral("settings.confirm_delete")));
    m_closeToTray = new QCheckBox(I18n::t(QStringLiteral("settings.close_to_tray")));
    m_closeToTray->setToolTip(I18n::t(QStringLiteral("settings.close_to_tray_tooltip")));

    // What a left click on the tray icon does: open the hub (default) or
    // show/hide all notes.
    m_leftClickBehavior = new QComboBox;
    m_leftClickBehavior->addItem(I18n::t(QStringLiteral("settings.left_click_hub")),
                                 QStringLiteral("hub"));
    m_leftClickBehavior->addItem(I18n::t(QStringLiteral("settings.left_click_toggle_notes")),
                                 QStringLiteral("toggle_notes"));
    m_leftClickBehavior->setToolTip(I18n::t(QStringLiteral("settings.left_click_tooltip")));
    m_keepOnShowDesktop = new QCheckBox(I18n::t(QStringLiteral("settings.keep_on_show_desktop")));
    m_keepOnShowDesktop->setToolTip(
        I18n::t(QStringLiteral("settings.keep_on_show_desktop_tooltip")));

    // Tray icon: presets plus an image file. Only meaningful while the app can
    // stay in the tray, but the choice is kept either way.
    m_trayIcon = new QComboBox;
    m_trayIcon->addItem(I18n::t(QStringLiteral("settings.tray_icon_auto")), UiHelpers::trayIconAuto());
    m_trayIcon->addItem(I18n::t(QStringLiteral("settings.tray_icon_app")), UiHelpers::trayIconApp());
    m_trayIcon->addItem(I18n::t(QStringLiteral("settings.tray_icon_custom")), UiHelpers::trayIconCustom());
    m_trayIcon->setToolTip(I18n::t(QStringLiteral("settings.tray_icon_tooltip")));
    m_trayIconPreview = new QLabel;
    m_trayIconPreview->setFixedSize(24, 24);
    m_trayIconPreview->setAlignment(Qt::AlignCenter);
    m_trayIconChoose = new QPushButton(I18n::t(QStringLiteral("settings.tray_icon_choose")));
    m_trayIconChoose->setCursor(Qt::PointingHandCursor);

    m_snap = new QCheckBox(I18n::t(QStringLiteral("settings.snap")));
    m_snap->setToolTip(I18n::t(QStringLiteral("settings.snap_tooltip")));
    m_updateCheck = new QCheckBox(I18n::t(QStringLiteral("settings.check_updates")));
    m_updateCheck->setToolTip(I18n::t(QStringLiteral("settings.check_updates_tooltip")));

    form->addRow(I18n::t(QStringLiteral("settings.default_theme")), m_defaultTheme);
    form->addRow(I18n::t(QStringLiteral("settings.default_position")), m_defaultLayer);
    form->addRow(QString(), m_keepOnShowDesktop);

    auto *sizeRow = new QHBoxLayout;
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->addWidget(m_defaultWidth);
    sizeRow->addWidget(new QLabel(QStringLiteral("X")));
    sizeRow->addWidget(m_defaultHeight);
    sizeRow->addStretch();
    form->addRow(I18n::t(QStringLiteral("settings.new_note_size")), sizeRow);

    form->addRow(I18n::t(QStringLiteral("settings.note_font")), m_fontFamily);
    form->addRow(I18n::t(QStringLiteral("settings.font_size")), m_fontSize);

    // Date/time format used for new note titles and for the trash dates:
    // exposed as a setting to ease a future i18n.
    m_dateFormat = new QLineEdit;
    m_dateFormat->setPlaceholderText(UiHelpers::defaultDateFormat());
    m_dateFormat->setToolTip(I18n::t(QStringLiteral("settings.date_format_tooltip")));
    form->addRow(I18n::t(QStringLiteral("settings.date_format")), m_dateFormat);

    form->addRow(QString(), m_autostart);
    form->addRow(QString(), m_confirmDelete);
    form->addRow(QString(), m_closeToTray);
    // This label is the longest in the form: wrap it onto two lines. The width
    // is the minimum that still fits two lines (plus one character of padding),
    // computed from the live text, so every translation gets its own word
    // boundaries instead of a fixed pixel value that clips the longer ones.
    auto *leftClickLabel = new QLabel(I18n::t(QStringLiteral("settings.left_click_behavior")));
    leftClickLabel->setWordWrap(true);
    leftClickLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    leftClickLabel->setFixedWidth(
        widthForLines(leftClickLabel->font(), leftClickLabel->text(), 2)
        + leftClickLabel->fontMetrics().horizontalAdvance(QLatin1Char('M')));
    leftClickLabel->setBuddy(m_leftClickBehavior);
    form->addRow(leftClickLabel, m_leftClickBehavior);

    auto *trayRow = new QHBoxLayout;
    trayRow->setContentsMargins(0, 0, 0, 0);
    trayRow->addWidget(m_trayIconPreview);
    trayRow->addWidget(m_trayIcon);
    trayRow->addWidget(m_trayIconChoose);
    trayRow->addStretch();
    form->addRow(I18n::t(QStringLiteral("settings.tray_icon")), trayRow);

    form->addRow(QString(), m_snap);
    form->addRow(QString(), m_updateCheck);

    auto *path = new QLabel(I18n::t(QStringLiteral("settings.data_path"))
                                .arg(Storage::instance().databasePath()));
    {
        QFont pathFont = path->font();
        pathFont.setItalic(true);
        path->setFont(pathFont);
    }
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(QString(), path);

    // Backup & restore: quick actions right under the data path.
    auto *backupCreate = UiHelpers::makeCardButton(I18n::t(QStringLiteral("backup.create")));
    auto *backupRestore = UiHelpers::makeCardButton(I18n::t(QStringLiteral("backup.restore")));
    auto *backupRow = new QHBoxLayout;
    backupRow->setContentsMargins(0, 0, 0, 0);
    backupRow->addWidget(backupCreate);
    backupRow->addWidget(backupRestore);
    backupRow->addStretch();
    form->addRow(QString(), backupRow);
    connect(backupCreate, &QPushButton::clicked, this, &SettingsTab::doBackup);
    connect(backupRestore, &QPushButton::clicked, this, &SettingsTab::doRestore);

    // --- theme editor ---
    auto *themesBox = new QGroupBox(I18n::t(QStringLiteral("settings.themes_title")));
    auto *tl = new QHBoxLayout(themesBox);

    m_themeList = new QListWidget;
    m_themeList->setFixedWidth(220);
    tl->addWidget(m_themeList);

    auto *editor = new QFormLayout;
    m_themeName = new QLineEdit;
    m_themeBody = new QPushButton;
    m_themeTitle = new QPushButton;
    m_themeText = new QPushButton;
    for (QPushButton *b : {m_themeBody, m_themeTitle, m_themeText}) {
        b->setFixedHeight(26);
        b->setCursor(Qt::PointingHandCursor);
    }
    editor->addRow(I18n::t(QStringLiteral("settings.theme_name")), m_themeName);
    editor->addRow(I18n::t(QStringLiteral("settings.theme_body")), m_themeBody);
    editor->addRow(I18n::t(QStringLiteral("settings.theme_title_bar")), m_themeTitle);
    editor->addRow(I18n::t(QStringLiteral("settings.theme_text")), m_themeText);

    m_themeNew = UiHelpers::makeCardButton(I18n::t(QStringLiteral("settings.theme_new")));
    m_themeDelete = UiHelpers::makeCardButton(I18n::t(QStringLiteral("delete")));
    m_themeRestore = UiHelpers::makeCardButton(I18n::t(QStringLiteral("restore")));
    m_themeSave = UiHelpers::makeCardButton(I18n::t(QStringLiteral("settings.theme_save")));
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_themeNew);
    buttons->addWidget(m_themeDelete);
    buttons->addWidget(m_themeRestore);
    buttons->addStretch();
    buttons->addWidget(m_themeSave);
    editor->addRow(QString(), buttons);

    tl->addLayout(editor, 1);

    root->addWidget(general);
    root->addWidget(themesBox, 1);

    // --- connections ---
    // Writes a single setting. Only the key that actually changed is written
    // (the editable font combo emits on every typed character), and
    // settingsChanged lets the app follow it immediately.
    auto save = [this](const QString &key, const QString &value) {
        Storage::instance().setSetting(key, value);
        emit settingsChanged();
    };
    // Rewrites every key; used before the language-change relaunch, when the
    // process is about to exit anyway.
    auto persistAll = [this] {
        Storage::instance().setSetting(QStringLiteral("language"), m_language->currentData().toString());
        Storage::instance().setSetting(QStringLiteral("appearance"), m_appearance->currentData().toString());
        Storage::instance().setSetting(QStringLiteral("default_theme"), m_defaultTheme->currentData().toString());
        Storage::instance().setSetting(QStringLiteral("default_layer"), m_defaultLayer->currentData().toString());
        Storage::instance().setSetting(QStringLiteral("default_width"), QString::number(m_defaultWidth->value()));
        Storage::instance().setSetting(QStringLiteral("default_height"), QString::number(m_defaultHeight->value()));
        Storage::instance().setSetting(QStringLiteral("font_family"), m_fontFamily->currentText());
        Storage::instance().setSetting(QStringLiteral("font_size"), QString::number(m_fontSize->value()));
        Storage::instance().setSetting(QStringLiteral("date_format"), m_dateFormat->text().trimmed());
        Storage::instance().setSetting(QStringLiteral("autostart"), m_autostart->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
        Storage::instance().setSetting(QStringLiteral("confirm_delete"), m_confirmDelete->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
        Storage::instance().setSetting(QStringLiteral("close_to_tray"), m_closeToTray->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
        Storage::instance().setSetting(QStringLiteral("tray_left_click"), m_leftClickBehavior->currentData().toString());
        Storage::instance().setSetting(QStringLiteral("tray_icon"), m_trayIcon->currentData().toString());
        Storage::instance().setSetting(QStringLiteral("keep_on_show_desktop"), m_keepOnShowDesktop->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
        Storage::instance().setSetting(QStringLiteral("snap"), m_snap->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
        Storage::instance().setSetting(QStringLiteral("update_check"), m_updateCheck->isChecked() ? QStringLiteral("1") : QStringLiteral("0"));
        emit settingsChanged();
    };
    // currentIndexChanged does not fire when the user re-selects the already
    // active item (e.g. the first theme, shown as preselected): in that case the
    // value would not be saved. activated also covers re-selection.
    connect(m_language, &QComboBox::activated, this, [this, save] {
        save(QStringLiteral("language"), m_language->currentData().toString());
    });
    connect(m_appearance, &QComboBox::activated, this, [this, save] {
        save(QStringLiteral("appearance"), m_appearance->currentData().toString());
    });
    connect(m_defaultTheme, &QComboBox::activated, this, [this, save] {
        save(QStringLiteral("default_theme"), m_defaultTheme->currentData().toString());
    });
    connect(m_defaultLayer, &QComboBox::activated, this, [this, save] {
        save(QStringLiteral("default_layer"), m_defaultLayer->currentData().toString());
    });
    connect(m_defaultWidth, &QSpinBox::valueChanged, this, [save](int value) {
        save(QStringLiteral("default_width"), QString::number(value));
    });
    connect(m_defaultHeight, &QSpinBox::valueChanged, this, [save](int value) {
        save(QStringLiteral("default_height"), QString::number(value));
    });
    connect(m_fontFamily, &QComboBox::currentTextChanged, this, [save](const QString &text) {
        save(QStringLiteral("font_family"), text);
    });
    connect(m_fontSize, &QSpinBox::valueChanged, this, [save](int value) {
        save(QStringLiteral("font_size"), QString::number(value));
    });
    connect(m_dateFormat, &QLineEdit::textChanged, this, [this, save](const QString &text) {
        save(QStringLiteral("date_format"), text.trimmed());
        // The date/time format also shows in the trash: request a redraw.
        emit dateFormatChanged();
    });
    connect(m_autostart, &QCheckBox::toggled, this, [save](bool checked) {
        save(QStringLiteral("autostart"), checked ? QStringLiteral("1") : QStringLiteral("0"));
    });
    connect(m_confirmDelete, &QCheckBox::toggled, this, [save](bool checked) {
        save(QStringLiteral("confirm_delete"), checked ? QStringLiteral("1") : QStringLiteral("0"));
    });
    connect(m_closeToTray, &QCheckBox::toggled, this, [save](bool checked) {
        save(QStringLiteral("close_to_tray"), checked ? QStringLiteral("1") : QStringLiteral("0"));
    });
    connect(m_leftClickBehavior, &QComboBox::activated, this, [this, save] {
        save(QStringLiteral("tray_left_click"), m_leftClickBehavior->currentData().toString());
    });
    connect(m_trayIcon, &QComboBox::activated, this, [this, save] {
        save(QStringLiteral("tray_icon"), m_trayIcon->currentData().toString());
        updateTrayIconPreview();
    });
    connect(m_trayIconChoose, &QPushButton::clicked, this, [this, save] {
        QString start = Storage::instance().setting(QStringLiteral("tray_icon_path"));
        if (start.isEmpty() || !QFileInfo::exists(start))
            start = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        const QString path = QFileDialog::getOpenFileName(
            this, I18n::t(QStringLiteral("settings.tray_icon_pick_title")), start,
            I18n::t(QStringLiteral("settings.tray_icon_filter")), nullptr,
            UiHelpers::fileDialogOptions());
        if (path.isEmpty())
            return;
        save(QStringLiteral("tray_icon_path"), path);
        updateTrayIconPreview();
    });
    connect(m_keepOnShowDesktop, &QCheckBox::toggled, this, [save](bool checked) {
        save(QStringLiteral("keep_on_show_desktop"),
             checked ? QStringLiteral("1") : QStringLiteral("0"));
    });
    connect(m_snap, &QCheckBox::toggled, this, [save](bool checked) {
        save(QStringLiteral("snap"), checked ? QStringLiteral("1") : QStringLiteral("0"));
    });
    connect(m_updateCheck, &QCheckBox::toggled, this, [save](bool checked) {
        save(QStringLiteral("update_check"), checked ? QStringLiteral("1") : QStringLiteral("0"));
    });

    // Language change needs a restart: save and relaunch with "--restart" so the
    // new process skips the single-instance probe.
    connect(m_restart, &QPushButton::clicked, this, [this, persistAll] {
        persistAll();
        QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                {QStringLiteral("--restart")});
        QCoreApplication::exit(0);
    });

    connect(m_themeList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *it) {
        if (it)
            loadThemeIntoEditor(it->data(Qt::UserRole).toString());
    });
    connect(m_themeBody, &QPushButton::clicked, this, [this] { pickColorFor(m_themeBody); });
    connect(m_themeTitle, &QPushButton::clicked, this, [this] { pickColorFor(m_themeTitle); });
    connect(m_themeText, &QPushButton::clicked, this, [this] { pickColorFor(m_themeText); });
    connect(m_themeSave, &QPushButton::clicked, this, &SettingsTab::saveCurrentTheme);
    connect(m_themeRestore, &QPushButton::clicked, this, &SettingsTab::restoreCurrentTheme);
    connect(m_themeNew, &QPushButton::clicked, this, [this] {
        Theme t;
        t.id = QStringLiteral("tema-") + QString::number(QDateTime::currentMSecsSinceEpoch());
        t.name = I18n::t(QStringLiteral("settings.theme_new"));
        t.body = QStringLiteral("#FCFC97");
        t.titleBar = Themes::darken(t.body, 0.92);
        t.text = QStringLiteral("#45353B");
        t.builtin = false;
        t.sort = Storage::instance().themes().size();
        Storage::instance().upsertTheme(t);
        refresh();
        for (int i = 0; i < m_themeList->count(); ++i)
            if (m_themeList->item(i)->data(Qt::UserRole).toString() == t.id)
                m_themeList->setCurrentRow(i);
    });
    connect(m_themeDelete, &QPushButton::clicked, this, [this] {
        QListWidgetItem *it = m_themeList->currentItem();
        if (!it)
            return;
        const QString id = it->data(Qt::UserRole).toString();
        const Theme t = Storage::instance().theme(id);
        if (t.builtin) {
            QMessageBox::information(this, I18n::t(QStringLiteral("settings.theme_dialog_title")),
                                     I18n::t(QStringLiteral("settings.theme_builtin_locked")));
            return;
        }
        Storage::instance().deleteTheme(id);
        refresh();
    });
}

void SettingsTab::refresh()
{
    loadIntoUi();
}

void SettingsTab::doBackup()
{
    QString dir = backupStartDir();
    const QString suggested = dir + QStringLiteral("/sticky-notes-backup-")
                              + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))
                              + QStringLiteral(".db");

    const QString path = QFileDialog::getSaveFileName(this,
                                                      I18n::t(QStringLiteral("backup.save_title")),
                                                      suggested,
                                                      I18n::t(QStringLiteral("backup.filter")),
                                                      nullptr,
                                                      UiHelpers::fileDialogOptions());
    if (path.isEmpty())
        return;

    QString error;
    if (Storage::instance().exportBackup(path, &error)) {
        QMessageBox::information(this, I18n::t(QStringLiteral("backup.dialog_title")),
                                 I18n::t(QStringLiteral("backup.done")).arg(path));
    } else {
        QMessageBox::warning(this, I18n::t(QStringLiteral("backup.dialog_title")),
                             I18n::t(QStringLiteral("backup.failed")).arg(error));
    }
}

void SettingsTab::doRestore()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      I18n::t(QStringLiteral("backup.open_title")),
                                                      backupStartDir(),
                                                      I18n::t(QStringLiteral("backup.filter")),
                                                      nullptr,
                                                      UiHelpers::fileDialogOptions());
    if (path.isEmpty())
        return;

    if (QMessageBox::question(this, I18n::t(QStringLiteral("backup.restore_confirm_title")),
                              I18n::t(QStringLiteral("backup.restore_confirm")))
        != QMessageBox::Yes)
        return;

    QString error;
    // The restore replaces the whole database: let the open notes persist any
    // edit still waiting for the debounced save, so it is not lost.
    emit flushPendingContent();
    if (!Storage::instance().importBackup(path, &error)) {
        QMessageBox::warning(this, I18n::t(QStringLiteral("backup.dialog_title")),
                             I18n::t(QStringLiteral("backup.restore_failed")).arg(error));
        return;
    }

    refresh();
    // Rebuild the note windows before the (modal) confirmation is shown.
    emit backupRestored();
    QMessageBox::information(this, I18n::t(QStringLiteral("backup.dialog_title")),
                             I18n::t(QStringLiteral("backup.restore_done")).arg(path));
}

void SettingsTab::applyColorToButton(QPushButton *b, const QString &hex)
{
    b->setProperty("hex", hex);
    // The picker shows only the chosen color: no hex code in the text (it stays
    // in the tooltip for those looking for it).
    b->setText(QString());
    b->setToolTip(hex);
    b->setMinimumWidth(48);
    b->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid #888;").arg(hex));
}

void SettingsTab::pickColorFor(QPushButton *button)
{
    const QColor cur(button->property("hex").toString());
    const QColor c = QColorDialog::getColor(cur.isValid() ? cur : Qt::yellow, this,
                                            I18n::t(QStringLiteral("settings.choose_color")));
    if (c.isValid())
        applyColorToButton(button, c.name());
}

void SettingsTab::loadThemeIntoEditor(const QString &themeId)
{
    const Theme t = Storage::instance().theme(themeId);
    if (!t.isValid())
        return;
    m_editingThemeId = t.id;
    m_themeName->setText(Themes::displayName(t));
    m_themeName->setEnabled(!t.builtin);
    applyColorToButton(m_themeBody, t.body);
    applyColorToButton(m_themeTitle, t.titleBar);
    applyColorToButton(m_themeText, t.text);
    m_themeDelete->setEnabled(!t.builtin);
}

void SettingsTab::saveCurrentTheme()
{
    if (m_editingThemeId.isEmpty())
        return;
    Theme t = Storage::instance().theme(m_editingThemeId);
    if (!t.isValid())
        return;
    // Builtin names are derived from the id: keep them stable, only custom
    // themes take the name from the field.
    if (!t.builtin)
        t.name = m_themeName->text().trimmed().isEmpty() ? t.name : m_themeName->text().trimmed();
    t.body = m_themeBody->property("hex").toString();
    t.titleBar = m_themeTitle->property("hex").toString();
    t.text = m_themeText->property("hex").toString();
    Storage::instance().upsertTheme(t);
    refresh();
    emit settingsChanged();
}

void SettingsTab::restoreCurrentTheme()
{
    if (m_editingThemeId.isEmpty())
        return;
    Theme t = Storage::instance().theme(m_editingThemeId);
    if (!t.isValid())
        return;
    // Built-in themes have a pristine definition in Themes::defaults(): put back
    // the original name and colors, undoing the user's edits. Custom themes have
    // no factory values, so restoring simply reloads the last saved state and
    // discards any unsaved edits in the editor.
    if (t.builtin) {
        for (const Theme &d : Themes::defaults())
            if (d.id == t.id) {
                t.name = d.name;
                t.body = d.body;
                t.titleBar = d.titleBar;
                t.text = d.text;
                t.sort = d.sort;
                break;
            }
    }
    Storage::instance().upsertTheme(t);
    refresh();
    emit settingsChanged();
}

void SettingsTab::loadIntoUi()
{
    // Widgets that emit when set programmatically are blocked while being
    // populated: without blocking, the transient values would be written back to
    // the settings (clobbering). The language/default-theme/default-layer combos
    // are connected to activated (user interaction only), so they need no
    // blocker.
    QSignalBlocker bWidth(m_defaultWidth);
    QSignalBlocker bHeight(m_defaultHeight);
    QSignalBlocker bFont(m_fontFamily);
    QSignalBlocker bSize(m_fontSize);
    QSignalBlocker bDate(m_dateFormat);
    QSignalBlocker bAuto(m_autostart);
    QSignalBlocker bConfirm(m_confirmDelete);
    QSignalBlocker bCloseTray(m_closeToTray);
    QSignalBlocker bShowDesktop(m_keepOnShowDesktop);
    QSignalBlocker bSnap(m_snap);
    QSignalBlocker bList(m_themeList);

    // language selector: "System" (resolved at startup) + the discovered ones
    m_language->clear();
    m_language->addItem(I18n::t(QStringLiteral("settings.system")), QStringLiteral("system"));
    for (const LanguageInfo &lang : I18n::availableLanguages())
        m_language->addItem(lang.name, lang.code);
    {
        const QString savedLang = Storage::instance().setting(QStringLiteral("language"), QStringLiteral("en"));
        int li = m_language->findData(savedLang);
        if (li < 0)
            li = m_language->findData(QStringLiteral("en"));
        m_language->setCurrentIndex(li >= 0 ? li : 0);
    }

    const QString appMode = Storage::instance().setting(QStringLiteral("appearance"), Appearance::kAuto);
    const int appearanceIndex = m_appearance->findData(appMode);
    m_appearance->setCurrentIndex(appearanceIndex >= 0 ? appearanceIndex : 0);

    // themes in the combos
    m_defaultTheme->clear();
    for (const Theme &t : Storage::instance().themes())
        m_defaultTheme->addItem(UiHelpers::swatchIcon(t.body), Themes::displayName(t), t.id);
    m_defaultTheme->addItem(UiHelpers::randomSwatchIcon(),
                            I18n::t(QStringLiteral("settings.random_color")),
                            Themes::kRandomId);
    const QString defTheme = Storage::instance().setting(QStringLiteral("default_theme"), Themes::kRandomId);
    const int ti = m_defaultTheme->findData(defTheme);
    m_defaultTheme->setCurrentIndex(ti >= 0 ? ti : 0);

    const QString defLayer = Storage::instance().setting(QStringLiteral("default_layer"), QStringLiteral("bottom"));
    m_defaultLayer->setCurrentIndex(m_defaultLayer->findData(defLayer) >= 0
                                        ? m_defaultLayer->findData(defLayer)
                                        : 0);

    m_defaultWidth->setValue(Storage::instance().setting(QStringLiteral("default_width"), QStringLiteral("230")).toInt());
    m_defaultHeight->setValue(Storage::instance().setting(QStringLiteral("default_height"), QStringLiteral("190")).toInt());

    m_fontFamily->setCurrentText(Storage::instance().setting(QStringLiteral("font_family"),
                                                             QStringLiteral("DejaVu Sans")));
    m_fontSize->setValue(Storage::instance().setting(QStringLiteral("font_size"), QStringLiteral("9")).toInt());
    m_dateFormat->setText(Storage::instance().setting(QStringLiteral("date_format"), UiHelpers::defaultDateFormat()));
    m_autostart->setChecked(Storage::instance().setting(QStringLiteral("autostart"), QStringLiteral("0")) == QLatin1String("1"));
    m_confirmDelete->setChecked(Storage::instance().setting(QStringLiteral("confirm_delete"), QStringLiteral("1")) != QLatin1String("0"));
    m_closeToTray->setChecked(Storage::instance().setting(QStringLiteral("close_to_tray"), QStringLiteral("0")) == QLatin1String("1"));
    const QString leftClick = Storage::instance().setting(QStringLiteral("tray_left_click"),
                                                          QStringLiteral("hub"));
    const int leftClickIndex = m_leftClickBehavior->findData(leftClick);
    m_leftClickBehavior->setCurrentIndex(leftClickIndex >= 0 ? leftClickIndex : 0);
    const QString trayMode = Storage::instance().setting(QStringLiteral("tray_icon"), UiHelpers::trayIconAuto());
    const int trayIndex = m_trayIcon->findData(trayMode);
    m_trayIcon->setCurrentIndex(trayIndex >= 0 ? trayIndex : 0);
    updateTrayIconPreview();
    m_keepOnShowDesktop->setChecked(
        Storage::instance().setting(QStringLiteral("keep_on_show_desktop"), QStringLiteral("1"))
        == QLatin1String("1"));
    m_snap->setChecked(Storage::instance().setting(QStringLiteral("snap"), QStringLiteral("1")) == QLatin1String("1"));
    m_updateCheck->setChecked(Storage::instance().setting(QStringLiteral("update_check"), QStringLiteral("1")) == QLatin1String("1"));

    // theme list
    const QString keep = m_editingThemeId;
    m_themeList->clear();
    for (const Theme &t : Storage::instance().themes()) {
        auto *it = new QListWidgetItem(UiHelpers::swatchIcon(t.body), Themes::displayName(t), m_themeList);
        it->setData(Qt::UserRole, t.id);
    }
    if (!keep.isEmpty())
        for (int i = 0; i < m_themeList->count(); ++i)
            if (m_themeList->item(i)->data(Qt::UserRole).toString() == keep) {
                m_themeList->setCurrentRow(i);
                break;
            }
    if (!m_themeList->currentItem() && m_themeList->count() > 0)
        m_themeList->setCurrentRow(0);

    // The list was populated under QSignalBlocker, so currentItemChanged never
    // fired: load the highlighted theme explicitly, otherwise the editor stays
    // empty (and "save" does nothing) until the user clicks another theme.
    if (QListWidgetItem *cur = m_themeList->currentItem())
        loadThemeIntoEditor(cur->data(Qt::UserRole).toString());
}

void SettingsTab::updateTrayIconPreview()
{
    const QString mode = m_trayIcon->currentData().toString();
    const QString path = Storage::instance().setting(QStringLiteral("tray_icon_path"));
    m_trayIconChoose->setEnabled(mode == UiHelpers::trayIconCustom());
    const QIcon icon = UiHelpers::trayIcon(mode, path);
    m_trayIconPreview->setPixmap(icon.pixmap(QSize(24, 24), devicePixelRatioF()));
    m_trayIconPreview->setToolTip(mode == UiHelpers::trayIconCustom() && !path.isEmpty()
                                      ? path
                                      : I18n::t(QStringLiteral("settings.tray_icon_tooltip")));
}
