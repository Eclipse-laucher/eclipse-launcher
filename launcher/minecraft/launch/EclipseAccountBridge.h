// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QTcpServer>

#include "minecraft/auth/MinecraftAccount.h"

class QTcpSocket;

/// Lets the ECLIPSE Client switch accounts without restarting the game. While the game runs, it answers on the loopback
/// interface, and only to whoever knows the key given to the game: the accounts of the launcher (names and UUIDs), and
/// on request a fresh session of one of them. Refresh tokens never leave the launcher.
///
/// One JSON object per line, both ways:
///   {"key": "...", "op": "list"}            -> {"accounts": [{"id", "name", "uuid", "type"}]}
///   {"key": "...", "op": "session", "id"}   -> {"name", "uuid", "token", "type"} or {"error"}
class EclipseAccountBridge : public QObject {
    Q_OBJECT
   public:
    explicit EclipseAccountBridge(QObject* parent = nullptr);

    /// Starts listening. False when no port could be opened: the game then runs without account switching.
    bool start();

    /// Gives the game the port and the key
    void addTo(QProcessEnvironment& environment) const;

   private:
    void accept();
    void handle(QTcpSocket* socket, const QByteArray& line);
    void sendSession(QPointer<QTcpSocket> socket, MinecraftAccountPtr account);
    static void reply(QTcpSocket* socket, const QJsonObject& object);

    QTcpServer m_server;
    QByteArray m_key;
};
