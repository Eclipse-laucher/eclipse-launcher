# ECLIPSE Launcher

Launcher de Minecraft para Linux e Windows, com o ECLIPSE Client incluído.

[Baixar a última versão](https://github.com/Eclipse-laucher/eclipse-launcher-releases/releases/latest)

> O ECLIPSE Launcher vem do código do [Prism Launcher](https://prismlauncher.org), mas não é o Prism Launcher: não é feito, apoiado nem
> afiliado ao projeto. Se algo der problema aqui, não relate a eles.

## O que tem

Na aba Play você joga, troca de versão e lê as notícias. Em Mods, cada mod é um card que dá para ligar, desligar ou remover, e a busca no
Modrinth e no CurseForge fica na mesma aba. Skins guarda a sua biblioteca de skins e capas, com prévia em 3D.

Servers junta os servidores de todas as instâncias numa lista, com o MOTD e quantos jogadores estão online. Em Settings, o essencial fica
em cards e as opções do Prism Launcher continuam todas lá, separadas por categoria.

O tema padrão é o do ECLIPSE. No Linux também dá para usar as cores do Noctalia.

Quando sai uma versão nova, o launcher avisa. Se você aceitar, ele confere o SHA-256 do arquivo e instala.

## ECLIPSE Client

É um pacote para Minecraft 26.2 (Fabric) que você instala pelo card na tela de versões. Traz mods de desempenho e um mod próprio, com HUD,
HUD de PvP e tela inicial. O `Shift` direito abre o menu. Como é uma instância comum, você adiciona e remove os mods que quiser.

O client é um programa à parte, só acompanha o launcher, e o código dele não é aberto.

## Instalar

| Sistema | Arquivo | Como |
| --- | --- | --- |
| Linux | `.tar.gz` | Extraia e rode `./install.sh` (só para o seu usuário, sem senha). Precisa do Qt 6.12 do sistema. |
| Linux | `.AppImage` | Dê permissão de execução e abra. Precisa de glibc 2.43 e de um processador x86-64-v3. |
| Windows 10 e 11 | `-Setup.exe` | Abra o instalador. É experimental e não é assinado, então o SmartScreen vai avisar. |
| Windows 10 e 11 | `-portable.zip` | Extraia e abra `eclipse-launcher.exe`. |

No Linux, se existir `~/.local/share/PrismLauncher`, o launcher usa as instâncias e contas de lá, com configurações próprias.
Não abra os dois ao mesmo tempo. Para separar, crie `~/.local/share/EclipseLauncher` antes do primeiro uso.

A lista de servidores é compartilhada: cada instância recebe os servidores que faltam nela. O original fica guardado ao lado, como
`servers.dat.12hr-backup`.

## Compilar

É um projeto CMake com Qt 6, como o Prism Launcher. No Arch Linux:

```sh
sudo pacman -S --needed base-devel cmake ninja extra-cmake-modules qt6-base qt6-svg qt6-networkauth qt6-5compat qt6-imageformats cmark libarchive qrencode tomlplusplus jdk17-openjdk
git clone --recurse-submodules https://github.com/Eclipse-laucher/eclipse-launcher.git
cd eclipse-launcher
JAVA_HOME=/usr/lib/jvm/java-17-openjdk cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
ninja -C build
```

## Licença

O launcher usa a [GPL-3.0](LICENSE), como o Prism Launcher e o MultiMC, de onde ele vem. Os detalhes estão em [COPYING.md](COPYING.md).
A fonte Nunito usa a [SIL Open Font License](launcher/resources/aura/OFL.txt).
O ECLIPSE Client não faz parte do launcher e não está sob essa licença.

Minecraft é da Mojang AB. Este projeto não é afiliado a ela.
