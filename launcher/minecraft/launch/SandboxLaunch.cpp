// SPDX-License-Identifier: GPL-3.0-only
#include "SandboxLaunch.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>

#include "Application.h"
#include "FileSystem.h"
#include "minecraft/MinecraftInstance.h"

namespace SandboxLaunch {

QString program()
{
#ifdef Q_OS_WIN
    const QString name = "eclipse-sandbox.exe";
#else
    const QString name = "eclipse-sandbox";
#endif
    const QString path = FS::PathCombine(QCoreApplication::applicationDirPath(), name);
    return QFileInfo(path).isExecutable() ? path : QString();
}

bool available(QString* reason)
{
    // Asking costs a process start, and the answer only changes when something is installed
    static bool s_ok = false;
    if (s_ok) {
        return true;
    }
    const QString path = program();
    if (path.isEmpty()) {
        if (reason) {
            *reason = QCoreApplication::translate("SandboxLaunch", "This version of the launcher has no sandbox.");
        }
        return false;
    }
    QProcess check;
    check.setProcessChannelMode(QProcess::MergedChannels);
    check.start(path, { "--check" });
    if (!check.waitForFinished(15000)) {
        check.kill();
        if (reason) {
            *reason = QCoreApplication::translate("SandboxLaunch", "The sandbox did not answer.");
        }
        return false;
    }
    const QString output = QString::fromLocal8Bit(check.readAll()).trimmed();
    s_ok = check.exitStatus() == QProcess::NormalExit && check.exitCode() == 0;
    if (!s_ok && reason) {
        *reason = output.isEmpty() ? QCoreApplication::translate("SandboxLaunch", "The sandbox does not work on this computer.") : output;
    }
    return s_ok;
}

QStringList arguments(MinecraftInstance* instance,
                      const QStringList& readPaths,
                      const QProcessEnvironment& environment,
                      const QStringList& command)
{
    auto* settings = APPLICATION->settings();
    QStringList out;

    out << "--home" << FS::PathCombine(APPLICATION->dataRoot(), "sandbox", "home");
    out << "--instance" << instance->gameRoot();
    // The instance folder also holds the natives and the local libraries
    out << "--write" << instance->instanceRoot();
    out << "--natives" << instance->getNativePath();
    out << "--assets" << FS::PathCombine(APPLICATION->dataRoot(), "assets");
    out << "--cwd" << instance->gameRoot();

    QSet<QString> reads;
    reads << FS::PathCombine(APPLICATION->dataRoot(), "libraries");
    for (const auto& path : readPaths) {
        const QFileInfo info(path);
        if (info.exists()) {
            reads << (info.isDir() ? info.absoluteFilePath() : info.absolutePath());
        }
    }
    if (settings->get("SandboxDownloads").toBool()) {
        reads << QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    }
    if (settings->get("SandboxDocuments").toBool()) {
        reads << QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    }
    for (const auto& path : reads) {
        if (!path.isEmpty() && QFileInfo::exists(path)) {
            out << "--read" << path;
        }
    }
    for (const auto& path : settings->get("SandboxExtraPaths").toStringList()) {
        if (!path.isEmpty() && QFileInfo(path).isDir()) {
            out << "--write" << path;
        }
    }
    // The account tokens must never be readable, even through a folder the player shared
    out << "--deny" << FS::PathCombine(APPLICATION->dataRoot(), "accounts.json");

    if (!settings->get("SandboxNetwork").toBool()) {
        out << "--no-network";
    }

    // Only some variables reach the game by default: pass on the ones the launcher sets or changes. Only by name: the
    // sandbox has them, and values on the command line could be read by any program (the account key is one).
    const auto system = QProcessEnvironment::systemEnvironment();
    for (const auto& key : environment.keys()) {
        if (!system.contains(key) || system.value(key) != environment.value(key)) {
            out << "--env" << key;
        }
    }

    out << "--" << command;
    return out;
}

}  // namespace SandboxLaunch
