#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSystemTrayIcon>

#include <KAboutData>
#include <KDBusService>
#include <KLocalizedQmlContext>
#include <KLocalizedString>

#include "app_info.hpp"
#include "backend/notification_backend.hpp"
#include "notification_center_client/version.hpp"
#include "notification_center_config.h"
#include "tray_icon.hpp"

int main(int argc, char* argv[]) {
    // QApplication rather than QGuiApplication: KDE's desktop style uses Qt Widgets internally.
    QApplication app(argc, argv);
    KLocalizedString::setApplicationDomain("notificationcenter");

    // Breeze-looking controls, unless the user picked a style through the environment.
    if (qEnvironmentVariableIsEmpty("QT_QUICK_CONTROLS_STYLE")) {
        QQuickStyle::setStyle(QStringLiteral("org.kde.desktop"));
    }

    KAboutData about(QString::fromLatin1(ncc::app::kAppComponent), i18nc("@title", "Notification Center"),
                     QString::fromUtf8(ncc::version().data(), static_cast<qsizetype>(ncc::version().size())),
                     i18n("Browse and dismiss saved desktop notifications"), KAboutLicense::Unknown);
    about.setLicense(KAboutLicense::GPL_V2, KAboutLicense::OrLaterVersions);
    // The app id (D-Bus name, Wayland app id, .desktop file name) comes from NCC_APP_ID in CMake.
    about.setOrganizationDomain(ncc::app::kAppDomain);
    about.setDesktopFileName(QString::fromLatin1(ncc::app::kAppId));
    about.setCopyrightStatement(i18n("© 2026 Amartya Datta Gupta"));
    // Shown on the About page, whose License section leaves out "or later".
    about.setOtherText(
        i18n("Notification Center keeps a history of your desktop notifications, so you can find, open and "
             "dismiss them later. Everything stays on your computer.\n\n"
             "Free software under the GNU General Public License, version 2 or later."));
    about.setHomepage(QStringLiteral("https://github.com/sigabrtio/linux-notification-center"));
    // No bug tracker yet (the default would send reports to KDE's).
    about.setBugAddress(QByteArray());
    KAboutData::setApplicationData(about);
    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("preferences-desktop-notification-bell")));

    const QCommandLineOption background(QStringLiteral("background"),
                                        i18nc("@info:shell", "Start in the system tray, without showing the window"));
    QCommandLineParser parser;
    parser.addOption(background);
    about.setupCommandLine(&parser);
    parser.process(app);  // Exits for --help, --version and options it doesn't know.
    about.processCommandLine(&parser);

    // One instance only: starting the app again raises the running window (see below).
    KDBusService service(KDBusService::Unique);

    QQmlApplicationEngine engine;
    KLocalization::setupLocalizedContext(&engine);  // i18n() in QML.
    if (parser.isSet(background)) {
        // Hidden until the tray icon is clicked or the app is started again. Even without a tray: at login
        // the desktop's may not be up yet, and the icon appears once it is.
        engine.setInitialProperties({{QStringLiteral("visible"), false}});
    }
    engine.loadFromModule("NotificationCenter", "Main");
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (window == nullptr) {
        return 1;
    }

    // Starting the app again (or clicking its launcher) brings this window back, even from the tray.
    QObject::connect(&service, &KDBusService::activateRequested, window,
                     [window, &background](const QStringList& arguments) {
                         if (arguments.contains(QStringLiteral("--") + background.names().first())) {
                             return;  // Already in the tray, or open: nothing to show.
                         }
                         window->show();
                         window->raise();
                         window->requestActivate();
                     });

    // The QML singleton, created by the engine; the tray reads the unread count from it.
    auto* backend =
        engine.singletonInstance<ncc::app::NotificationBackend*>("NotificationCenter", "NotificationBackend");
    ncc::app::TrayIcon tray(window, backend, nullptr);

    // Closing the window only hides it; whether the app keeps running in the tray is decided here.
    // (Qt's "quit when the last window closes" can't be relied on: the tray item keeps the app
    // alive by itself.) Quit stays available from the tray menu and with Ctrl+Q.
    app.setQuitOnLastWindowClosed(false);
    QObject::connect(window, &QQuickWindow::closing, &app, []() {
        const bool keep_running =
            NotificationCenterConfig::self()->closeToTray() && QSystemTrayIcon::isSystemTrayAvailable();
        if (!keep_running) {
            QCoreApplication::quit();
        }
    });

    return app.exec();
}
