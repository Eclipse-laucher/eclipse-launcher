// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include "minecraft/auth/MinecraftAccount.h"

class QLocalSocket;
class MinecraftInstance;

/// Shows the launcher and the instance being played on Discord, through the IPC socket of the local client.
class DiscordPresence : public QObject {
    Q_OBJECT
   public:
    explicit DiscordPresence(QString clientId, QObject* parent = nullptr);
    ~DiscordPresence() override;

    void setEnabled(bool enabled);

    /// Follows an instance that is about to launch, so it shows while it runs.
    void watch(MinecraftInstance* instance);

    /// Call again when the default account changes.
    void updateActivity();

   private:
    enum Opcode : qint32 { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };

    void tryConnect();
    void disconnectNow();
    void readFrames();
    void sendFrame(Opcode opcode, const QJsonObject& payload);
    void onRunningChanged(MinecraftInstance* instance, bool running);
    QJsonObject activity() const;

    QString m_clientId;
    QLocalSocket* m_socket = nullptr;
    QTimer m_retry;
    QByteArray m_buffer;
    bool m_enabled = false;
    bool m_ready = false;
    qint64 m_launcherStarted = 0;

    /// Running instances, oldest first: the newest one is shown.
    QList<QPointer<MinecraftInstance>> m_running;
    QHash<MinecraftInstance*, qint64> m_started;
    QHash<MinecraftInstance*, MinecraftAccountPtr> m_accounts;
    QList<QPointer<MinecraftInstance>> m_watched;
};
