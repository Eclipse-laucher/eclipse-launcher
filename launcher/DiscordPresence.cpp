// SPDX-License-Identifier: GPL-3.0-only
#include "DiscordPresence.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QUrl>
#include <QUuid>
#include <QtEndian>

#include "Application.h"
#include "BuildConfig.h"
#include "LaunchController.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/auth/AccountList.h"
#include "minecraft/PackProfile.h"

namespace {
constexpr int s_retryMs = 15000;
constexpr int s_headerSize = 8;
constexpr qsizetype s_maxText = 128;

/// Discord refuses texts shorter than 2 or longer than 128 characters.
QString fitText(QString text)
{
    text = text.simplified();
    if (text.size() > s_maxText) {
        text = text.left(s_maxText - 1) + QChar(0x2026);
    }
    while (text.size() < 2) {
        text += ' ';
    }
    return text;
}

/// Where the Discord client listens. On Windows these are named pipes.
QStringList socketCandidates()
{
    QStringList out;
#ifdef Q_OS_WIN
    for (int i = 0; i < 10; i++) {
        out << QString("discord-ipc-%1").arg(i);
    }
#else
    QStringList bases;
    for (const char* var : { "XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP" }) {
        const QString value = qEnvironmentVariable(var);
        if (!value.isEmpty() && !bases.contains(value)) {
            bases << value;
        }
    }
    if (!bases.contains("/tmp")) {
        bases << "/tmp";
    }
    // Native, Flatpak and Snap builds of Discord, and Vesktop
    const QStringList subdirs = { "",
                                  "app/com.discordapp.Discord",
                                  "app/com.discordapp.DiscordCanary",
                                  ".flatpak/com.discordapp.Discord/xdg-run",
                                  "snap.discord",
                                  "snap.discord-canary",
                                  ".flatpak/dev.vencord.Vesktop/xdg-run",
                                  "app/dev.vencord.Vesktop" };
    for (const auto& base : bases) {
        for (const auto& sub : subdirs) {
            for (int i = 0; i < 10; i++) {
                const QString path = QDir(QDir(base).filePath(sub)).filePath(QString("discord-ipc-%1").arg(i));
                if (QFileInfo::exists(path)) {
                    out << path;
                }
            }
        }
    }
#endif
    return out;
}

QString loaderName(PackProfile* profile)
{
    static const QList<QPair<QString, QString>> s_loaders = { { "net.fabricmc.fabric-loader", "Fabric" },
                                                              { "org.quiltmc.quilt-loader", "Quilt" },
                                                              { "net.neoforged", "NeoForge" },
                                                              { "net.minecraftforge", "Forge" } };
    for (const auto& [uid, name] : s_loaders) {
        if (!profile->getComponentVersion(uid).isEmpty()) {
            return name;
        }
    }
    return {};
}

/// The account's skin head in 3D, with the hat layer
QString headUrl(const MinecraftAccountPtr& account)
{
    if (!account || !account->hasProfile()) {
        return {};
    }
    // Offline accounts have made-up UUIDs, so their name is the only way to find a skin
    const QString who = account->accountType() == AccountType::Offline ? account->profileName() : account->profileId();
    return QString("https://mc-heads.net/head/%1/128").arg(QString::fromUtf8(QUrl::toPercentEncoding(who)));
}

bool hasEclipseClient(MinecraftInstance* instance)
{
    return !QDir(instance->modsRoot()).entryList({ "eclipseclient-*.jar" }, QDir::Files).isEmpty();
}
}  // namespace

DiscordPresence::DiscordPresence(QString clientId, QObject* parent)
    : QObject(parent), m_clientId(std::move(clientId)), m_launcherStarted(QDateTime::currentSecsSinceEpoch())
{
    m_retry.setInterval(s_retryMs);
    connect(&m_retry, &QTimer::timeout, this, &DiscordPresence::tryConnect);
}

DiscordPresence::~DiscordPresence()
{
    disconnectNow();
}

void DiscordPresence::setEnabled(bool enabled)
{
    if (m_clientId.isEmpty() || enabled == m_enabled) {
        return;
    }
    m_enabled = enabled;
    if (enabled) {
        tryConnect();
        m_retry.start();
    } else {
        m_retry.stop();
        disconnectNow();
    }
}

void DiscordPresence::watch(MinecraftInstance* instance)
{
    if (!instance) {
        return;
    }
    for (const auto& known : m_watched) {
        if (known == instance) {
            return;
        }
    }
    m_watched << instance;
    connect(instance, &BaseInstance::runningStatusChanged, this,
            [this, instance](bool running) { onRunningChanged(instance, running); });
}

void DiscordPresence::onRunningChanged(MinecraftInstance* instance, bool running)
{
    m_running.removeAll(nullptr);
    m_running.removeAll(instance);
    if (running) {
        m_running << instance;
        m_started[instance] = QDateTime::currentSecsSinceEpoch();
        if (auto* controller = instance->launchController()) {
            m_accounts[instance] = controller->accountToUse();
        }
    } else {
        m_started.remove(instance);
        m_accounts.remove(instance);
    }
    updateActivity();
}

void DiscordPresence::tryConnect()
{
    if (!m_enabled || m_socket) {
        return;
    }
    for (const auto& name : socketCandidates()) {
        auto* socket = new QLocalSocket(this);
        socket->connectToServer(name);
        if (!socket->waitForConnected(500)) {
            delete socket;
            continue;
        }
        m_socket = socket;
        m_buffer.clear();
        m_ready = false;
        connect(socket, &QLocalSocket::readyRead, this, &DiscordPresence::readFrames);
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            if (m_socket == socket) {
                m_socket = nullptr;
                m_ready = false;
                socket->deleteLater();
            }
        });
        sendFrame(Handshake, { { "v", 1 }, { "client_id", m_clientId } });
        return;
    }
}

void DiscordPresence::disconnectNow()
{
    if (!m_socket) {
        return;
    }
    auto* socket = m_socket;
    m_socket = nullptr;
    m_ready = false;
    socket->disconnect(this);
    // Leaving clears the activity on Discord's side
    socket->disconnectFromServer();
    socket->deleteLater();
}

void DiscordPresence::readFrames()
{
    if (!m_socket) {
        return;
    }
    m_buffer += m_socket->readAll();
    while (m_buffer.size() >= s_headerSize) {
        const auto opcode = qFromLittleEndian<qint32>(m_buffer.constData());
        const auto length = qFromLittleEndian<qint32>(m_buffer.constData() + 4);
        if (length < 0) {
            disconnectNow();
            return;
        }
        if (m_buffer.size() < s_headerSize + length) {
            return;
        }
        const auto body = QJsonDocument::fromJson(m_buffer.mid(s_headerSize, length)).object();
        m_buffer.remove(0, s_headerSize + length);

        switch (opcode) {
            case Ping:
                sendFrame(Pong, body);
                break;
            case Close:
                qWarning() << "Discord closed the Rich Presence connection:" << body["message"].toString();
                disconnectNow();
                return;
            case Frame:
                if (body["cmd"].toString() == "DISPATCH" && body["evt"].toString() == "READY") {
                    m_ready = true;
                    updateActivity();
                } else if (body["evt"].toString() == "ERROR") {
                    qWarning() << "Discord refused the Rich Presence update:" << body["data"].toObject()["message"].toString();
                }
                break;
            default:
                break;
        }
    }
}

void DiscordPresence::sendFrame(Opcode opcode, const QJsonObject& payload)
{
    if (!m_socket) {
        return;
    }
    const auto body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    QByteArray frame(s_headerSize, Qt::Uninitialized);
    qToLittleEndian<qint32>(opcode, frame.data());
    qToLittleEndian<qint32>(static_cast<qint32>(body.size()), frame.data() + 4);
    m_socket->write(frame + body);
    m_socket->flush();
}

QJsonObject DiscordPresence::activity() const
{
    QJsonObject out;
    MinecraftInstance* current = nullptr;
    for (auto it = m_running.crbegin(); it != m_running.crend(); ++it) {
        if (*it) {
            current = *it;
            break;
        }
    }

    MinecraftAccountPtr account = current ? m_accounts.value(current) : nullptr;
    if (!account && APPLICATION->accounts()) {
        account = APPLICATION->accounts()->defaultAccount();
    }
    QJsonObject assets;
    if (!BuildConfig.DISCORD_LARGE_IMAGE.isEmpty()) {
        assets["large_image"] = BuildConfig.DISCORD_LARGE_IMAGE;
        assets["large_text"] = fitText(BuildConfig.LAUNCHER_DISPLAYNAME);
        // Discord shows the small image only next to a large one
        if (const auto head = headUrl(account); !head.isEmpty()) {
            assets["small_image"] = head;
            assets["small_text"] = fitText(account->profileName());
        }
        out["assets"] = assets;
    }

    if (!current) {
        out["details"] = fitText(tr("In the launcher"));
        out["timestamps"] = QJsonObject{ { "start", m_launcherStarted } };
        return out;
    }

    auto* profile = current->getPackProfile();
    QStringList state;
    const QString version = profile->getComponentVersion("net.minecraft");
    if (!version.isEmpty()) {
        state << tr("Minecraft %1").arg(version);
    }
    if (const auto loader = loaderName(profile); !loader.isEmpty()) {
        state << loader;
    }

    out["details"] = fitText(hasEclipseClient(current) ? tr("Playing ECLIPSE Client") : tr("Playing %1").arg(current->name()));
    if (!state.isEmpty()) {
        out["state"] = fitText(state.join(QString(" %1 ").arg(QChar(0x00B7))));
    }
    out["timestamps"] = QJsonObject{ { "start", m_started.value(current, m_launcherStarted) } };
    return out;
}

void DiscordPresence::updateActivity()
{
    if (!m_ready) {
        return;
    }
    const QJsonObject args{ { "pid", static_cast<qint64>(QCoreApplication::applicationPid()) }, { "activity", activity() } };
    sendFrame(Frame, { { "cmd", "SET_ACTIVITY" }, { "args", args }, { "nonce", QUuid::createUuid().toString(QUuid::WithoutBraces) } });
}
