// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QString>
#include <functional>

class MinecraftInstance;

/// The ECLIPSE Client that comes with the launcher
namespace Aura {
/// Empty if this launcher has none
QString clientPack();
/// The Minecraft version it is for
QString clientGameVersion();
/// Null if it is not installed
MinecraftInstance* clientInstance();
/// Replaces older versions of the client mod. Everything else in the instances belongs to the player.
void updateClientMods();
/// Before a launch: installs the latest loader, which loads the client in the game, and takes old copies of the
/// client out of the mods folder. Then invokes the callback on every outcome.
void updateClientMod(MinecraftInstance* instance, std::function<void()> callback);
/// Removes the temporary Eclipse client mod after Minecraft exits.
void removeTemporaryClientMod(MinecraftInstance* instance);
/// Removes the Eclipse Client JARs when the feature is disabled.
void removeInstalledClientMod(MinecraftInstance* instance);
}  // namespace Aura
