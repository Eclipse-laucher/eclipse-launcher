// SPDX-License-Identifier: GPL-3.0-only
#include "EclipseAccountBridge.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QTcpSocket>

#include "Application.h"
#include "minecraft/auth/AccountList.h"
#include "minecraft/auth/AuthFlow.h"

namespace {
/// Longest request line: anything longer is not from the client
constexpr qsizetype s_maxLine = 4096;

/// The UUID as the game parses it, with dashes
QString dashedUuid(QString id)
{
    id.remove('-');
    if (id.size() != 32) {
        return id;
    }
    return id.left(8) + '-' + id.mid(8, 4) + '-' + id.mid(12, 4) + '-' + id.mid(16, 4) + '-' + id.mid(20);
}

/// The profile of an offline account is made from its name, like the launcher does when it starts the game
QString uuidOf(MinecraftAccountPtr account)
{
    if (account->hasProfile()) {
        return dashedUuid(account->profileId());
    }
    return MinecraftAccount::uuidFromUsername(account->profileName()).toString(QUuid::WithoutBraces);
}

bool usable(MinecraftAccountPtr account)
{
    if (account->accountType() == AccountType::Offline) {
        return !account->profileName().isEmpty();
    }
    return account->accountType() == AccountType::MSA && account->hasProfile() && account->ownsMinecraft();
}

MinecraftAccountPtr findAccount(const QString& id)
{
    auto* accounts = APPLICATION->accounts();
    for (int i = 0; i < accounts->count(); i++) {
        auto account = accounts->at(i);
        if (account->internalId() == id && usable(account)) {
            return account;
        }
    }
    return MinecraftAccountPtr();
}
}  // namespace

EclipseAccountBridge::EclipseAccountBridge(QObject* parent) : QObject(parent)
{
    connect(&m_server, &QTcpServer::newConnection, this, &EclipseAccountBridge::accept);
}

bool EclipseAccountBridge::start()
{
    QByteArray key(32, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32*>(key.data()), key.size() / sizeof(quint32));
    m_key = key.toHex();
    return m_server.listen(QHostAddress::LocalHost, 0);
}

void EclipseAccountBridge::addTo(QProcessEnvironment& environment) const
{
    if (!m_server.isListening()) {
        return;
    }
    environment.insert("ECLIPSE_ACCOUNTS_PORT", QString::number(m_server.serverPort()));
    environment.insert("ECLIPSE_ACCOUNTS_KEY", QString::fromLatin1(m_key));
}

void EclipseAccountBridge::accept()
{
    while (auto* socket = m_server.nextPendingConnection()) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
            while (socket->canReadLine()) {
                handle(socket, socket->readLine(s_maxLine).trimmed());
            }
            if (socket->bytesAvailable() > s_maxLine) {
                socket->abort();
            }
        });
    }
}

void EclipseAccountBridge::handle(QTcpSocket* socket, const QByteArray& line)
{
    const auto request = QJsonDocument::fromJson(line).object();
    const QByteArray key = request.value("key").toString().toLatin1();
    // Compared in constant time, so the key can not be guessed a character at a time
    const auto digest = [](const QByteArray& value) {
        return QMessageAuthenticationCode::hash(value, "eclipse-accounts", QCryptographicHash::Sha256);
    };
    if (key.isEmpty() || digest(key) != digest(m_key)) {
        socket->abort();
        return;
    }

    const QString op = request.value("op").toString();
    if (op == "list") {
        QJsonArray list;
        auto* accounts = APPLICATION->accounts();
        for (int i = 0; i < accounts->count(); i++) {
            auto account = accounts->at(i);
            if (!usable(account)) {
                continue;
            }
            list.append(QJsonObject{ { "id", account->internalId() },
                                     { "name", account->profileName() },
                                     { "uuid", uuidOf(account) },
                                     { "type", account->typeString() } });
        }
        reply(socket, { { "accounts", list } });
    } else if (op == "session") {
        auto account = findAccount(request.value("id").toString());
        if (!account) {
            reply(socket, { { "error", tr("This account is no longer in the launcher.") } });
            return;
        }
        sendSession(socket, account);
    } else {
        reply(socket, { { "error", "unknown op" } });
    }
}

void EclipseAccountBridge::sendSession(QPointer<QTcpSocket> socket, MinecraftAccountPtr account)
{
    const auto send = [socket, account] {
        if (!socket) {
            return;
        }
        if (account->accountType() == AccountType::Offline) {
            reply(socket, { { "name", account->profileName() }, { "uuid", uuidOf(account) }, { "token", "0" }, { "type", "offline" } });
        } else if (account->accountState() == AccountState::Online && !account->accessToken().isEmpty()) {
            reply(socket,
                  { { "name", account->profileName() }, { "uuid", uuidOf(account) }, { "token", account->accessToken() }, { "type", "msa" } });
        } else {
            const QString error = account->lastError();
            reply(socket, { { "error", error.isEmpty() ? tr("Sign in to this account again in the launcher.") : error } });
        }
    };

    const auto state = account->accountState();
    const bool fresh = state == AccountState::Online && !account->shouldRefresh();
    if (account->accountType() == AccountType::Offline || fresh) {
        send();
        return;
    }
    // The token may be expired: refresh it first, as a launch would
    auto task = account->refresh();
    connect(task.get(), &Task::finished, this, send);
    if (!task->isRunning()) {
        task->start();
    }
}

void EclipseAccountBridge::reply(QTcpSocket* socket, const QJsonObject& object)
{
    socket->write(QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n');
    socket->flush();
}
