#include "tray_icon.hpp"

#include <KLocalizedString>
#include <KStatusNotifierItem>

#include "app_info.hpp"
#include "backend/notification_backend.hpp"

ncc::app::TrayIcon::TrayIcon(QWindow* window, ncc::app::NotificationBackend* backend, QObject* parent)
    : QObject(parent), item(new KStatusNotifierItem(QString::fromLatin1(ncc::app::kAppId), this)), backend(backend) {
    item->setCategory(KStatusNotifierItem::ApplicationStatus);
    item->setTitle(i18nc("@title", "Notification Center"));
    item->setAssociatedWindow(window);  // Left click toggles it.

    connect(backend, &NotificationBackend::countsChanged, this, &TrayIcon::update_status);
    connect(backend, &NotificationBackend::statusChanged, this, &TrayIcon::update_status);
    update_status();
}

void ncc::app::TrayIcon::update_status() {
    const int unread = backend->unread_count();
    const bool connected = backend->connected();

    item->setStatus(unread > 0 ? KStatusNotifierItem::Active : KStatusNotifierItem::Passive);
    item->setIconByName(unread > 0 ? QStringLiteral("notification-active") : QStringLiteral("notification-inactive"));
    item->setToolTipTitle(i18nc("@title", "Notification Center"));
    item->setToolTipSubTitle(!connected ? i18nc("@info:tooltip", "Not connected to notification-centerd")
                             : unread > 0
                                 ? i18ncp("@info:tooltip", "%1 unread notification", "%1 unread notifications", unread)
                                 : i18nc("@info:tooltip", "No unread notifications"));
}
