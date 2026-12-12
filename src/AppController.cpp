#include "AppController.h"
#include "Appearance.h"
#include "I18n.h"
#include "NoteWindow.h"
#include "HubWindow.h"
#include "Platform.h"
#include "Storage.h"
#include "Themes.h"
#include "UiHelpers.h"

#include <QApplication>
#include <QAction>
#include <QEvent>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QMessageBox>
#include <QRandomGenerator>
#include <QScreen>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QDateTime>
#include <QDebug>

namespace {
const char *kServerName = "sticky-notes-single-instance";
} // namespace

AppController::AppController(QObject *parent)
    : QObject(parent)
{
}

AppController::~AppController() = default;

bool AppController::init(QString *errorOut)
{
    return Storage::instance().open(errorOut);
}

bool AppController::listenForSecondInstance(QString *errorOut)
{
    QLocalServer::removeServer(QString::fromLatin1(kServerName));
    m_server = new QLocalServer(this);
    if (!m_server->listen(QString::fromLatin1(kServerName))) {
        if (errorOut)
            *errorOut = m_server->errorString();
        return false;
    }
    connect(m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket *s = m_server->nextPendingConnection()) {
            connect(s, &QLocalSocket::disconnected, s, &QLocalSocket::deleteLater);
            // A normal second launch asks for the hub ("show"); an autostart
            // launch only probes the running instance and sends nothing.
            s->waitForReadyRead(500);
            if (s->readAll() == QByteArrayLiteral("show"))
                showHub();
        }
    });
    return true;
}

void AppController::start(bool startHidden)
{
    // Created before the hub: InfoTab receives it and runs the manual check,
    // while the daily automatic check is driven from here.
    m_updater = new Updater(this);
    connect(m_updater, &Updater::checkFinished, this, &AppController::onUpdateCheckFinished);

    m_hub = new HubWindow(m_updater);
    connect(m_hub, &HubWindow::newNoteRequested, this, &AppController::onNewNote);
    connect(m_hub, &HubWindow::noteVisibilityToggled, this, &AppController::onVisibilityToggled);
    connect(m_hub, &HubWindow::deleteNoteRequested, this, &AppController::onDeleteNote);
    connect(m_hub, &HubWindow::showAllNotesRequested, this, &AppController::showAllNotes);
    connect(m_hub, &HubWindow::hideAllNotesRequested, this, &AppController::hideAllNotes);
    connect(m_hub, &HubWindow::restoreNoteRequested, this, &AppController::onRestoreNote);
    connect(m_hub, &HubWindow::purgeNoteRequested, this, &AppController::onPurgeNote);
    connect(m_hub, &HubWindow::purgeAllRequested, this, &AppController::onPurgeAll);
    connect(m_hub, &HubWindow::settingsChanged, this, &AppController::onSettingsChanged);
    connect(m_hub, &HubWindow::flushPendingContent, this, &AppController::onFlushPendingContent);
    connect(m_hub, &HubWindow::backupRestored, this, &AppController::onBackupRestored);
    connect(m_hub, &HubWindow::quitRequested, this, &AppController::onQuitRequested);

    setupTray();
    updateTrayVisibility();

    // Follow the screen topology: when a monitor is unplugged (or its geometry
    // changes) the notes that lived on it must be pulled back onto the
    // remaining screens, otherwise their saved coordinates stay off-screen and
    // they vanish until a restart. The relayout is deferred to the next event
    // loop turn so every screen update has settled (the new primary included).
    m_screenTimer = new QTimer(this);
    m_screenTimer->setSingleShot(true);
    m_screenTimer->setInterval(0);
    connect(m_screenTimer, &QTimer::timeout, this, &AppController::relayoutNotesOnScreens);
    connect(qApp, &QGuiApplication::screenAdded, this, [this](QScreen *s) {
        connectScreen(s);
        m_screenTimer->start();
    });
    connect(qApp, &QGuiApplication::screenRemoved, this, [this] { m_screenTimer->start(); });
    connect(qApp, &QGuiApplication::primaryScreenChanged, this, [this] { m_screenTimer->start(); });
    for (QScreen *s : QGuiApplication::screens())
        connectScreen(s);

    // The scroll position is not tracked incrementally and the body content is
    // saved with a debounce: flush both for every open note right before the
    // app exits (the event loop no longer runs timers after quit()).
    connect(QApplication::instance(), &QCoreApplication::aboutToQuit, this, [this] {
        qInfo() << "[app] exit requested: flushing" << m_windows.size() << "note(s)";
        for (NoteWindow *w : std::as_const(m_windows)) {
            w->flushPendingSave();
            w->persistScroll();
        }
        qInfo() << "[app] flush complete";
    });

    for (const Note &n : Storage::instance().notes(false))
        if (n.visible)
            ensureWindow(n);

    if (startHidden) {
        // Autostart at login: only the notes appear on the desktop, the hub
        // stays out of the way. With "close to system tray" it goes to the tray,
        // otherwise it is minimized to the taskbar so it can be reopened.
        if (closeToTrayEnabled())
            m_hub->hide();
        else
            m_hub->showMinimized();
    } else {
        m_hub->show();
        m_hub->raise();
        m_hub->activateWindow();
        // Not on an autostart launch: the hub is hidden there and a dialog
        // would pop up over the desktop at login.
        maybeAutoCheckUpdates();
    }

    applyAutostart();
}

void AppController::showHub()
{
    if (!m_hub)
        return;
    m_hub->show();
    m_hub->setWindowState((m_hub->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    m_hub->raise();
    m_hub->activateWindow();
    // The app may stay in the tray for days: catch up when the hub is opened.
    maybeAutoCheckUpdates();
}

NoteWindow *AppController::ensureWindow(const Note &note)
{
    if (NoteWindow *existing = m_windows.value(note.id)) {
        existing->show();
        return existing;
    }

    auto *w = new NoteWindow(note);
    m_windows.insert(note.id, w);

    connect(w, &NoteWindow::contentEdited, this, [](qint64 id, const QString &t, const QString &c) {
        Storage::instance().updateContent(id, t, c);
    });
    connect(w, &NoteWindow::geometryEdited, this, [](qint64 id, int x, int y, int ww, int hh,
                                                     const QString &screenKey) {
        Storage::instance().saveNotePlacement(id, x, y, ww, hh, screenKey);
    });
    connect(w, &NoteWindow::themeEdited, this, [](qint64 id, const QString &themeId) {
        Storage::instance().updateTheme(id, themeId);
    });
    connect(w, &NoteWindow::layerEdited, this, [](qint64 id, const QString &layer) {
        Storage::instance().updateLayer(id, layer);
    });
    connect(w, &NoteWindow::collapsedEdited, this, [](qint64 id, bool collapsed) {
        Storage::instance().updateCollapsed(id, collapsed);
    });
    connect(w, &NoteWindow::lockedEdited, this, [](qint64 id, bool locked) {
        Storage::instance().updateLocked(id, locked);
    });
    connect(w, &NoteWindow::scrollEdited, this, [](qint64 id, int scroll) {
        Storage::instance().updateScroll(id, scroll);
    });
    connect(w, &NoteWindow::opacityEdited, this, [](qint64 id, int opacity) {
        Storage::instance().updateOpacity(id, opacity);
    });
    connect(w, &NoteWindow::deleteRequested, this, &AppController::onDeleteNote);
    connect(w, &NoteWindow::deletePermanentlyRequested,
            this, &AppController::onDeleteNotePermanently);
    connect(w, &NoteWindow::hideRequested, this, [this](qint64 id) { onVisibilityToggled(id, false); });
    connect(w, &NoteWindow::newNoteRequested, this, &AppController::onNewNote);
    connect(w, &NoteWindow::duplicateRequested, this, [this](qint64 id) {
        Note src = Storage::instance().note(id);
        if (!src.id)
            return;
        src.id = -1;
        const QPoint p = cascadePosition();
        src.x = p.x();
        src.y = p.y();
        const qint64 newId = Storage::instance().insertNote(src);
        if (newId > 0) {
            Note n = Storage::instance().note(newId);
            ensureWindow(n)->activate();
            if (m_hub)
                m_hub->refresh();
        }
    });
    connect(w, &NoteWindow::settingsRequested, this, &AppController::showHub);

    // Records the first placement (per-screen position + last screen key) now
    // that the signals are connected.
    w->ensureOnScreen();

    w->show();
    return w;
}

void AppController::removeWindow(qint64 id)
{
    if (NoteWindow *w = m_windows.take(id))
        w->deleteLater();
}

QPoint AppController::cascadePosition() const
{
    const int n = m_windows.size();
    const QRect screen = QApplication::primaryScreen()->availableGeometry();
    int x = screen.x() + 120 + (n % 10) * 32;
    int y = screen.y() + 100 + (n % 10) * 28;
    x = qBound(screen.x() + 10, x, screen.right() - 320);
    y = qBound(screen.y() + 10, y, screen.bottom() - 280);
    return QPoint(x, y);
}

void AppController::connectScreen(QScreen *screen)
{
    connect(screen, &QScreen::geometryChanged, this, [this] { m_screenTimer->start(); });
    connect(screen, &QScreen::availableGeometryChanged, this, [this] { m_screenTimer->start(); });
}

void AppController::relayoutNotesOnScreens()
{
    for (NoteWindow *w : std::as_const(m_windows))
        w->ensureOnScreen();
}

void AppController::createNewNote()
{
    Note n;

    // Default title: "Note <date/time>", with the format configurable in the
    // settings ("date_format" key).
    const QString dateFormat = Storage::instance().setting(QStringLiteral("date_format"),
                                                           QStringLiteral("dd/MM/yyyy HH:mm"));
    n.title = I18n::t(QStringLiteral("note.default_title")) + QStringLiteral(" ")
              + QDateTime::currentDateTime().toString(dateFormat.isEmpty()
                                                          ? QStringLiteral("dd/MM/yyyy HH:mm")
                                                          : dateFormat);

    // "Random": picks one of the available themes at random for each new note.
    QString themeId = Storage::instance().setting(QStringLiteral("default_theme"), Themes::kRandomId);
    if (themeId == Themes::kRandomId) {
        const QList<Theme> themes = Storage::instance().themes();
        if (!themes.isEmpty())
            themeId = themes.at(QRandomGenerator::global()->bounded(themes.size())).id;
    }
    n.themeId = themeId;

    n.layer = Storage::instance().setting(QStringLiteral("default_layer"), QStringLiteral("bottom"));
    const QPoint p = cascadePosition();
    n.x = p.x();
    n.y = p.y();
    n.w = qBound(120, Storage::instance().setting(QStringLiteral("default_width"),
                                                  QStringLiteral("230")).toInt(), 4000);
    n.h = qBound(100, Storage::instance().setting(QStringLiteral("default_height"),
                                                  QStringLiteral("190")).toInt(), 4000);
    n.visible = true;

    const qint64 id = Storage::instance().insertNote(n);
    if (id <= 0)
        return;
    Note saved = Storage::instance().note(id);
    ensureWindow(saved)->activate();
    if (m_hub)
        m_hub->refresh();
}

void AppController::onNewNote()
{
    createNewNote();
}

void AppController::onVisibilityToggled(qint64 id, bool visible)
{
    Storage::instance().setVisible(id, visible);
    if (visible) {
        Note n = Storage::instance().note(id);
        NoteWindow *w = ensureWindow(n);
        // Keep the window's own visible flag in sync (ensureWindow only shows an
        // existing one) and bring it back on screen if needed.
        w->setVisibleState(true);
        w->activate();
    } else if (NoteWindow *w = m_windows.value(id)) {
        w->setVisibleState(false);
    }
    if (m_hub)
        m_hub->refresh();
}

void AppController::showAllNotes()
{
    bool changed = false;
    for (const Note &n : Storage::instance().notes(false)) {
        if (n.visible)
            continue;
        Storage::instance().setVisible(n.id, true);
        ensureWindow(n)->setVisibleState(true);
        changed = true;
    }
    if (changed && m_hub)
        m_hub->refresh();
}

void AppController::hideAllNotes()
{
    bool changed = false;
    for (const Note &n : Storage::instance().notes(false)) {
        if (!n.visible)
            continue;
        Storage::instance().setVisible(n.id, false);
        if (NoteWindow *w = m_windows.value(n.id))
            w->setVisibleState(false);
        changed = true;
    }
    if (changed && m_hub)
        m_hub->refresh();
}

void AppController::onDeleteNote(qint64 id)
{
    if (Storage::instance().setting(QStringLiteral("confirm_delete"), QStringLiteral("1")) != QLatin1String("0")) {
        const Note n = Storage::instance().note(id);
        const QString name = n.title.trimmed().isEmpty() ? UiHelpers::untitled() : n.title;
        if (QMessageBox::question(m_hub, I18n::t(QStringLiteral("note.delete")),
                                  I18n::t(QStringLiteral("note.confirm_delete")).arg(name))
            != QMessageBox::Yes)
            return;
    }
    Storage::instance().softDelete(id);
    removeWindow(id);
    if (m_hub)
        m_hub->refresh();
}

void AppController::onDeleteNotePermanently(qint64 id)
{
    // Only used for an empty note (see NoteWindow::isBodyEmpty()): there is no
    // content to recover, so skip the trash and the confirmation dialog.
    Storage::instance().purge(id);
    removeWindow(id);
    if (m_hub)
        m_hub->refresh();
}

void AppController::onRestoreNote(qint64 id)
{
    Storage::instance().restore(id);

    // Deleting a note also closed its window (onDeleteNote -> removeWindow), and
    // Storage::restore() only flips the row back: without reopening it the note
    // shows up in the hub (with its "Hide" button, i.e. visible=1) but never
    // reappears on screen. Recreate the window for the notes that were visible.
    const Note n = Storage::instance().note(id);
    if (n.id && !n.deleted && n.visible)
        ensureWindow(n)->setVisibleState(true);

    if (m_hub)
        m_hub->refresh();
}

void AppController::onPurgeNote(qint64 id)
{
    Storage::instance().purge(id);
    if (m_hub)
        m_hub->refresh();
}

void AppController::onPurgeAll()
{
    for (const Note &n : Storage::instance().notes(true))
        if (n.deleted)
            removeWindow(n.id);
    Storage::instance().purgeAllDeleted();
    if (m_hub)
        m_hub->refresh();
}

void AppController::onSettingsChanged()
{
    // The palette must be in place before applyTheme() recolors the note links.
    Appearance::applyStored();
    const bool snap = Storage::instance().setting(QStringLiteral("snap"), QStringLiteral("1"))
                      == QLatin1String("1");
    const bool keepOnShowDesktop =
        Storage::instance().setting(QStringLiteral("keep_on_show_desktop"), QStringLiteral("1"))
        == QLatin1String("1");
    for (NoteWindow *w : std::as_const(m_windows)) {
        w->applyTheme(Storage::instance().note(w->noteId()).themeId);
        w->setSnappingEnabled(snap);
        w->setKeepOnShowDesktop(keepOnShowDesktop);
    }
    applyAutostart();
    updateTrayIcon();
    updateTrayVisibility();
}

void AppController::onFlushPendingContent()
{
    for (NoteWindow *w : std::as_const(m_windows))
        w->flushPendingSave();
}

void AppController::onBackupRestored()
{
    // A restore replaces every note, so the old windows point to ids that no
    // longer exist: close them all and reopen the visible notes of the backup.
    const QList<qint64> ids = m_windows.keys();
    for (qint64 id : ids)
        removeWindow(id);

    for (const Note &n : Storage::instance().notes(false))
        if (n.visible)
            ensureWindow(n);

    // A backup carries the settings too: follow the restored tray icon and
    // appearance mode.
    Appearance::applyStored();
    updateTrayIcon();

    if (m_hub)
        m_hub->refresh();
}

bool AppController::closeToTrayEnabled() const
{
    return Storage::instance().setting(QStringLiteral("close_to_tray"), QStringLiteral("0")) == QLatin1String("1")
           && m_tray && m_tray->isVisible();
}

void AppController::onQuitRequested()
{
    // Closing the hub (X) or the "Quit app" button only hides it when the
    // "close to tray" option is on: the tray menu offers the real quit.
    if (closeToTrayEnabled()) {
        qInfo() << "[app] close requested: hiding the hub to the tray";
        if (m_hub)
            m_hub->hide();
        return;
    }
    qInfo() << "[app] quit requested: stopping";
    QCoreApplication::exit(0);
}

void AppController::maybeAutoCheckUpdates()
{
    if (!m_updater || !m_updater->canSelfUpdate() || m_updater->busy())
        return;
    if (Storage::instance().setting(QStringLiteral("update_check"), QStringLiteral("1"))
        != QLatin1String("1"))
        return;

    // At most once a day; the timestamp is written by onUpdateCheckFinished.
    constexpr qint64 kOneDaySeconds = 24 * 60 * 60;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 last = Storage::instance()
                            .setting(QStringLiteral("update_last_check"), QStringLiteral("0"))
                            .toLongLong();
    if (last > 0 && now - last < kOneDaySeconds)
        return;

    m_updater->checkNow(false);
}

void AppController::onUpdateCheckFinished(const Updater::CheckResult &result, bool userInitiated)
{
    if (result.ok)
        Storage::instance().setSetting(QStringLiteral("update_last_check"),
                                       QString::number(QDateTime::currentSecsSinceEpoch()));

    // Manual checks: InfoTab reports "up to date", errors and the install prompt.
    if (userInitiated || !result.ok || !result.updateAvailable)
        return;

    // "Later" in a previous prompt: do not propose the same version again
    // (a manual check still shows it).
    const QString skipped =
        Storage::instance().setting(QStringLiteral("update_skipped_version"));
    if (!skipped.isEmpty() && skipped == result.latestVersion)
        return;

    if (m_hub && m_hub->isVisible()) {
        m_hub->promptForUpdate(result);
    } else if (m_tray && m_tray->isVisible()) {
        // The hub is hidden: notify through the tray and open the dialog on
        // click. Without a tray there is nothing to disturb the user with; the
        // manual check in the Info tab remains available.
        m_pendingUpdate = result;
        m_hasPendingUpdate = true;
        m_tray->showMessage(I18n::t(QStringLiteral("app.update_tray_title")),
                            I18n::t(QStringLiteral("app.update_tray_text")).arg(result.latestTag),
                            QSystemTrayIcon::Information, 10000);
    }
}

void AppController::setupTray()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable())
        return;

    m_tray = new QSystemTrayIcon(UiHelpers::trayIcon(
                                     Storage::instance().setting(QStringLiteral("tray_icon"),
                                                                 UiHelpers::trayIconAuto()),
                                     Storage::instance().setting(QStringLiteral("tray_icon_path"))),
                                 this);
    m_tray->setToolTip(QStringLiteral("Sticky Notes"));

    // Follow Plasma color-scheme changes: retint the glyph with the new
    // foreground color (white on dark, dark on light).
    qApp->installEventFilter(this);

    auto *menu = new QMenu(m_hub);
    QAction *newNote = menu->addAction(UiHelpers::menuIcon(QStringLiteral("document-new")),
                                       I18n::t(QStringLiteral("new_note")));
    connect(newNote, &QAction::triggered, this, &AppController::onNewNote);
    menu->addSeparator();
    QAction *show = menu->addAction(
        UiHelpers::menuIcon(QStringLiteral("window-restore"), QStringLiteral("view-restore")),
        I18n::t(QStringLiteral("app.tray_show")));
    connect(show, &QAction::triggered, this, &AppController::showHub);
    QAction *closeHub = menu->addAction(
        UiHelpers::menuIcon(QStringLiteral("window-close")),
        I18n::t(QStringLiteral("app.tray_close")));
    connect(closeHub, &QAction::triggered, this, [this] {
        if (m_hub)
            m_hub->hide();
    });
    // Only a hub currently on screen can be closed. The state is evaluated
    // when the menu opens: the hub can be hidden or minimized behind our back.
    connect(menu, &QMenu::aboutToShow, this, [this, closeHub] {
        const bool open = m_hub && m_hub->isVisible()
                          && !(m_hub->windowState() & Qt::WindowMinimized);
        closeHub->setEnabled(open);
    });
    menu->addSeparator();
    QAction *showNotes = menu->addAction(
        UiHelpers::menuIcon(QStringLiteral("view-visible"), QStringLiteral("view-restore")),
        I18n::t(QStringLiteral("notes.show_all")));
    connect(showNotes, &QAction::triggered, this, &AppController::showAllNotes);
    QAction *hideNotes = menu->addAction(
        UiHelpers::menuIcon(QStringLiteral("view-hidden")),
        I18n::t(QStringLiteral("notes.hide_all")));
    connect(hideNotes, &QAction::triggered, this, &AppController::hideAllNotes);
    menu->addSeparator();
    QAction *quit = menu->addAction(UiHelpers::menuIcon(QStringLiteral("application-exit")),
                                    I18n::t(QStringLiteral("app.quit")));
    connect(quit, &QAction::triggered, this, [] {
        qInfo() << "[app] quit requested from the tray";
        // Unconditional exit: quit() also asks the windows to close, and the
        // hub's closeEvent is diverted by "close to system tray".
        QCoreApplication::exit(0);
    });
    m_tray->setContextMenu(menu);

    connect(m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason != QSystemTrayIcon::Trigger && reason != QSystemTrayIcon::DoubleClick)
            return;
        const bool toggleNotes =
            Storage::instance().setting(QStringLiteral("tray_left_click"), QStringLiteral("hub"))
            == QLatin1String("toggle_notes");
        if (!toggleNotes) {
            showHub();
            return;
        }
        // Only a single click toggles: a double click would otherwise toggle
        // twice (Trigger, then DoubleClick) and leave the notes as they were.
        if (reason == QSystemTrayIcon::DoubleClick)
            return;
        bool anyVisible = false;
        for (const Note &n : Storage::instance().notes(false))
            if (n.visible) {
                anyVisible = true;
                break;
            }
        if (anyVisible)
            hideAllNotes();
        else
            showAllNotes();
    });

    // An update found while the hub was hidden was announced through the tray:
    // clicking the notification opens the hub with the update dialog.
    connect(m_tray, &QSystemTrayIcon::messageClicked, this, [this] {
        if (!m_hasPendingUpdate)
            return;
        m_hasPendingUpdate = false;
        showHub();
        if (m_hub)
            m_hub->promptForUpdate(m_pendingUpdate);
    });
}

void AppController::updateTrayVisibility()
{
    if (!m_tray)
        return;
    m_tray->setVisible(Storage::instance().setting(QStringLiteral("close_to_tray"), QStringLiteral("0")) == QLatin1String("1"));
}

void AppController::updateTrayIcon()
{
    if (!m_tray)
        return;
    m_tray->setIcon(UiHelpers::trayIcon(
        Storage::instance().setting(QStringLiteral("tray_icon"), UiHelpers::trayIconAuto()),
        Storage::instance().setting(QStringLiteral("tray_icon_path"))));
}

bool AppController::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::ApplicationPaletteChange && m_tray
        && Storage::instance().setting(QStringLiteral("tray_icon"), UiHelpers::trayIconAuto())
               == UiHelpers::trayIconAuto())
        updateTrayIcon();
    return QObject::eventFilter(watched, event);
}

void AppController::applyAutostart()
{
    // Inside the Flatpak the sandbox redirects XDG_CONFIG_HOME to
    // ~/.var/app/<id>/config, a directory the host session never reads. The
    // manifest grants --filesystem=xdg-config/autostart:create, which binds the
    // real ~/.config/autostart at that path: write there, and restart the app
    // through "flatpak run" because /app/bin is read-only and only exists
    // inside the sandbox.
    const bool flatpak = Platform::isFlatpak();
    const QString dir = flatpak
                            ? QDir::homePath() + QStringLiteral("/.config/autostart")
                            : QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                                  + QStringLiteral("/autostart");
    QDir().mkpath(dir);
    const QString file = dir + QStringLiteral("/sticky-notes.desktop");

    const bool enabled = Storage::instance().setting(QStringLiteral("autostart"), QStringLiteral("0")) == QLatin1String("1");
    if (!enabled) {
        QFile::remove(file);
        return;
    }

    const QString exec = flatpak
                             ? QStringLiteral("flatpak run %1").arg(Platform::flatpakAppId())
                             : QStringLiteral("\"%1\"").arg(QCoreApplication::applicationFilePath());

    QFile f(file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return;
    QTextStream out(&f);
    out << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=Sticky Notes\n"
        << "Comment=" << I18n::t(QStringLiteral("app.autostart_comment")) << "\n"
        << "Exec=" << exec << " --autostart\n"
        << "Icon=" << (flatpak ? Platform::flatpakAppId() : QStringLiteral("sticky-notes"))
        << "\n"
        << "Terminal=false\n"
        << "X-GNOME-Autostart-enabled=true\n"
        << "OnlyShowIn=KDE;\n";
}
