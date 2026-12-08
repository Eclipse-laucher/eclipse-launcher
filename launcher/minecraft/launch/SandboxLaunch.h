// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

class MinecraftInstance;

/// Runs the game through eclipse-sandbox, which isolates it from the rest of the computer: it only sees the instance,
/// the files it needs to start and what the Sandbox settings allow.
namespace SandboxLaunch {

/// The eclipse-sandbox program installed next to the launcher, or empty when it is missing
QString program();

/// Whether the sandbox works on this computer. If not, the reason is put in `reason`.
bool available(QString* reason = nullptr);

/// The arguments of eclipse-sandbox that run `command` for the instance. `readPaths` are the files the game must read
/// to start (the libraries of the class path, the launcher jars). `environment` is the one the sandbox is started with:
/// variables the launcher adds are passed on by name.
QStringList arguments(MinecraftInstance* instance,
                      const QStringList& readPaths,
                      const QProcessEnvironment& environment,
                      const QStringList& command);

}  // namespace SandboxLaunch
