// SPDX-License-Identifier: GPL-3.0-only
#include "AuraClient.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QVersionNumber>

#include "Application.h"
#include "FileSystem.h"
#include "InstanceList.h"
#include "archive/ArchiveReader.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"
#include "AuraVersion.h"

namespace {
constexpr qsizetype s_maxReleaseJson = 1024 * 1024;
constexpr qsizetype s_maxClientJar = 256 * 1024 * 1024;

QNetworkRequest createRequest(const QUrl& url)
{
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, APPLICATION->getUserAgent());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(30000);
    return request;
}

/// The mod in a mods folder, also if it is turned off
QFileInfo installedMod(MinecraftInstance* instance)
{
    const auto files = QDir(instance->modsRoot()).entryInfoList({ "eclipseclient-*.jar", "eclipseclient-*.jar.disabled" }, QDir::Files);
    return files.isEmpty() ? QFileInfo() : files.first();
}

QFileInfo temporaryLoaderMod(MinecraftInstance* instance)
{
    const auto files = QDir(instance->modsRoot()).entryInfoList({ "eclipseclient-loader-*.jar", "eclipseclient-loader-*.jar.disabled" }, QDir::Files);
    return files.isEmpty() ? QFileInfo() : files.first();
}

QVersionNumber versionOf(const QString& fileName)
{
    static const QRegularExpression s_version("^eclipseclient-(\\d+(?:\\.\\d+)*)\\.jar");
    return QVersionNumber::fromString(s_version.match(fileName).captured(1));
}

void replaceClientMod(MinecraftInstance* instance, const QString& name, const QByteArray& data)
{
    const auto mod = installedMod(instance);
    if (instance->isRunning() || !mod.isFile() || mod.fileName() == name || mod.fileName() == name + ".disabled") {
        return;
    }
    if (versionOf(mod.fileName()) >= versionOf(name)) {
        return;
    }

    const auto target = FS::PathCombine(mod.absolutePath(), name + (mod.fileName().endsWith(".disabled") ? ".disabled" : ""));
    if (auto result = FS::write(target, data); !result) {
        qWarning() << "Could not update the client mod:" << result.error();
        return;
    }
    QFile::remove(mod.absoluteFilePath());
    qDebug() << "Updated the client mod of" << instance->name() << "to" << versionOf(name).toString();
}

/// The loader keeps the client in the "eclipse-client" folder of the instance and loads it from there. A copy in
/// "mods" would load twice, and the old client from the pack has another mod id, so both would run.
void removeClientsFromMods(MinecraftInstance* instance)
{
    QDir mods(instance->modsRoot());
    for (const auto& file : mods.entryInfoList({ "Eclipse-client-*.jar", "eclipseclient-*.jar" }, QDir::Files)) {
        if (!file.fileName().startsWith("eclipseclient-loader-") && !QFile::remove(file.absoluteFilePath())) {
            qWarning() << "Could not remove the Eclipse Client from the mods folder:" << file.absoluteFilePath();
        }
    }
}
}  // namespace

QString Aura::clientPack()
{
    return APPLICATION->getJarPath("eclipse-client.mrpack");
}

QString Aura::clientGameVersion()
{
    static const QString s_version = [] {
        MMCZip::ArchiveReader reader(clientPack());
        const auto index = reader.readFile("modrinth.index.json");
        return index ? QJsonDocument::fromJson(*index).object()["dependencies"].toObject()["minecraft"].toString() : QString();
    }();
    return s_version;
}

MinecraftInstance* Aura::clientInstance()
{
    auto* instances = APPLICATION->instances();
    for (int i = 0; i < instances->count(); i++) {
        if (installedMod(instances->at(i)).isFile()) {
            return instances->at(i);
        }
    }
    return nullptr;
}

void Aura::updateClientMods()
{
    static bool s_checkStarted = false;
    if (s_checkStarted) {
        return;
    }
    s_checkStarted = true;

    auto* reply = APPLICATION->network()->get(createRequest(QUrl(QString::fromLatin1(Aura::CLIENT_UPDATE_URL))));
    QObject::connect(reply, &QNetworkReply::finished, APPLICATION, [reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "Could not look for Eclipse Client updates:" << reply->errorString();
            return;
        }

        const auto body = reply->read(s_maxReleaseJson);
        const auto release = QJsonDocument::fromJson(body).object();
        QString name;
        QUrl downloadUrl;
        QString sha256;

        for (const auto& value : release["assets"].toArray()) {
            const auto asset = value.toObject();
            const auto assetName = asset["name"].toString();
            const auto url = QUrl(asset["browser_download_url"].toString());
            if (assetName.startsWith("eclipseclient-loader-") && assetName.endsWith(".jar") && url.scheme() == "https") {
                name = assetName;
                downloadUrl = url;
                const auto digest = asset["digest"].toString();
                if (digest.startsWith("sha256:")) {
                    sha256 = digest.mid(7).toLower();
                }
                break;
            }
        }

        if (name.isEmpty() || downloadUrl.isEmpty() || versionOf(name).isNull()) {
            qDebug() << "No valid Eclipse Client JAR is published in the latest release";
            return;
        }

        auto* download = APPLICATION->network()->get(createRequest(downloadUrl));
        QObject::connect(download, &QNetworkReply::finished, APPLICATION, [download, name, sha256] {
            download->deleteLater();
            if (download->error() != QNetworkReply::NoError) {
                qWarning() << "Could not download Eclipse Client update:" << download->errorString();
                return;
            }

            const auto data = download->read(s_maxClientJar + 1);
            if (data.size() > s_maxClientJar) {
                qWarning() << "The Eclipse Client JAR is too large";
                return;
            }
            if (!sha256.isEmpty()) {
                const auto actual = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
                if (actual != sha256) {
                    qWarning() << "The downloaded Eclipse Client JAR failed checksum verification";
                    return;
                }
            }

            auto* instances = APPLICATION->instances();
            for (int i = 0; i < instances->count(); i++) {
                replaceClientMod(instances->at(i), name, data);
            }
        });
    });
}

void Aura::removeTemporaryClientMod(MinecraftInstance* instance)
{
    if (!instance) {
        return;
    }
    const auto mod = temporaryLoaderMod(instance);
    if (!mod.isFile()) {
        return;
    }
    if (mod.fileName().startsWith("eclipseclient-")) {
        if (!QFile::remove(mod.absoluteFilePath())) {
            qWarning() << "Could not remove temporary Eclipse Client mod:" << mod.absoluteFilePath();
        }
    }
}

void Aura::updateClientMod(MinecraftInstance* instance, std::function<void()> callback)
{
    if (!instance) {
        if (callback) callback();
        return;
    }
    removeClientsFromMods(instance);

    auto* reply = APPLICATION->network()->get(createRequest(QUrl(QString::fromLatin1(Aura::CLIENT_UPDATE_URL))));
    QObject::connect(reply, &QNetworkReply::finished, APPLICATION, [reply, instance, callback] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "Could not check Eclipse Client loader update:" << reply->errorString();
            if (callback) callback();
            return;
        }

        const auto release = QJsonDocument::fromJson(reply->read(s_maxReleaseJson)).object();
        QString name;
        QUrl downloadUrl;
        QString sha256;
        for (const auto& value : release["assets"].toArray()) {
            const auto asset = value.toObject();
            const auto assetName = asset["name"].toString();
            const auto url = QUrl(asset["browser_download_url"].toString());
            if (assetName.startsWith("eclipseclient-loader-") && assetName.endsWith(".jar") && url.scheme() == "https") {
                name = assetName;
                downloadUrl = url;
                const auto digest = asset["digest"].toString();
                if (digest.startsWith("sha256:")) sha256 = digest.mid(7).toLower();
                break;
            }
        }
        if (name.isEmpty() || downloadUrl.isEmpty()) {
            if (callback) callback();
            return;
        }

        auto* download = APPLICATION->network()->get(createRequest(downloadUrl));
        QObject::connect(download, &QNetworkReply::finished, APPLICATION, [download, instance, callback, name, sha256] {
            download->deleteLater();
            if (download->error() == QNetworkReply::NoError) {
                const auto data = download->read(s_maxClientJar + 1);
                if (data.size() <= s_maxClientJar) {
                    const auto actual = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
                    if (sha256.isEmpty() || actual == sha256) {
                        const auto mods = QDir(instance->modsRoot());
                        for (const auto& old : mods.entryInfoList({ "eclipseclient-loader-*.jar", "eclipseclient-loader-*.jar.disabled" }, QDir::Files)) {
                            if (old.fileName() != name && old.fileName() != name + ".disabled") QFile::remove(old.absoluteFilePath());
                        }
                        const auto target = FS::PathCombine(instance->modsRoot(), name);
                        if (FS::write(target, data)) {
                            qDebug() << "Installed Eclipse Client loader" << name;
                        } else {
                            qWarning() << "Could not install Eclipse Client loader" << target;
                        }
                    }
                }
            }
            if (callback) callback();
        });
    });
}

void Aura::removeInstalledClientMod(MinecraftInstance* instance)
{
    if (instance) {
        removeClientsFromMods(instance);
    }
}
