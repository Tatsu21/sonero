#include "ui/Notifier.h"

#include <iterator>

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QJsonObject>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QVariantMap>

#include "config/SettingsStore.h"

namespace sonar::ui {

namespace {
const QString kService = QStringLiteral("org.freedesktop.Notifications");
const QString kPath = QStringLiteral("/org/freedesktop/Notifications");
}  // namespace

Notifier::Notifier(config::SettingsStore* settings, QObject* parent)
    : QObject(parent), settings_(settings) {
    if (settings_ != nullptr) {
        enabled_ = settings_->value(QStringLiteral("general"), QStringLiteral("notifications"))
                       .toBool(true);
    }
    // Route click / dismissal callbacks from the notification service back to us.
    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.connect(kService, kPath, kService, QStringLiteral("ActionInvoked"), this,
                SLOT(onActionInvoked(uint, QString)));
    bus.connect(kService, kPath, kService, QStringLiteral("NotificationClosed"), this,
                SLOT(onNotificationClosed(uint, uint)));
}

void Notifier::setEnabled(bool on) {
    enabled_ = on;
    if (settings_ != nullptr) {
        settings_->putValue(QStringLiteral("general"), QStringLiteral("notifications"), on);
    }
}

void Notifier::setTray(QSystemTrayIcon* tray) {
    tray_ = tray;
    if (tray_ == nullptr) return;
    connect(tray_, &QSystemTrayIcon::messageClicked, this, [this] {
        if (trayClickable_) emit activated();
    });
}

void Notifier::notify(const QString& title, const QString& body, Urgency urgency,
                      const QString& icon, bool clickable, const QString& key) {
    if (!enabled_) return;
#ifdef Q_OS_WIN
    // No notification service: the tray icon's own toast. A newer message replaces the
    // one on screen, which is what a key asks for anyway.
    Q_UNUSED(icon);
    Q_UNUSED(key);
    if (tray_ != nullptr) {
        trayClickable_ = clickable;
        tray_->showMessage(title, body,
                           urgency == Critical ? QSystemTrayIcon::Warning
                                               : QSystemTrayIcon::Information,
                           urgency == Low ? 4000 : 8000);
    }
    return;
#endif
    QDBusMessage msg =
        QDBusMessage::createMethodCall(kService, kPath, kService, QStringLiteral("Notify"));

    QVariantMap hints;
    hints[QStringLiteral("urgency")] = QVariant::fromValue(static_cast<uchar>(urgency));
    hints[QStringLiteral("desktop-entry")] = QStringLiteral("Sonero");
    if (!key.isEmpty()) {
        hints[QStringLiteral("transient")] = true;  // don't pile up in the history
    }

    // A "default" action is the one most servers (GNOME Shell, KDE) invoke when the
    // notification body itself is clicked.
    QStringList actions;
    if (clickable) {
        actions << QStringLiteral("default") << QStringLiteral("Open");
    }

    msg << QStringLiteral("Sonero")                                          // app_name
        << keyedIds_.value(key, 0U)                                              // replaces_id
        << (icon.isEmpty() ? QStringLiteral("audio-headphones") : icon)          // app_icon
        << title                                                                 // summary
        << body                                                                  // body
        << actions                                                               // actions
        << hints                                                                 // hints
        << -1;                                                                   // expire_timeout

    QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg);
    if (!clickable && key.isEmpty()) return;  // fire-and-forget; no need to track the returned id
    // Remember the notification id so we can match its ActionInvoked callback
    // and replace it on the next notification with the same key.
    auto* watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, clickable, key](QDBusPendingCallWatcher* w) {
                const QDBusPendingReply<uint> reply = *w;
                if (reply.isValid()) {
                    if (clickable) {
                        clickableIds_.insert(reply.value());
                    }
                    if (!key.isEmpty()) {
                        keyedIds_.insert(key, reply.value());
                    }
                }
                w->deleteLater();
            });
}

void Notifier::onActionInvoked(uint id, const QString& actionKey) {
    Q_UNUSED(actionKey);
    if (clickableIds_.remove(id)) {
        emit activated();
    }
}

void Notifier::onNotificationClosed(uint id, uint reason) {
    Q_UNUSED(reason);
    clickableIds_.remove(id);  // stop tracking a notification that is gone
    for (auto it = keyedIds_.begin(); it != keyedIds_.end();) {
        it = it.value() == id ? keyedIds_.erase(it) : std::next(it);
    }
}

}  // namespace sonar::ui
