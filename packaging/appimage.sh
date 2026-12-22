#!/bin/sh
# Monta o AppImage a partir da pasta instalada:  packaging/appimage.sh PASTA SAIDA.AppImage
# Para com erro se faltar algum plugin do Qt, porque sem eles o launcher nem abre.
set -eu
[ $# -eq 2 ] || { echo "Uso: $0 PASTA_COM_BIN_E_SHARE SAIDA.AppImage"; exit 1; }
root=$(readlink -f "$(dirname "$(readlink -f "$0")")/..")
from=$(readlink -f "$1")
out=$(readlink -f "$2")
tools=${ECLIPSE_APPIMAGE_TOOLS:-$HOME/.local/opt/buildtools/appimage}
app="$(dirname "$out")/AppDir"
log="$(dirname "$out")/appimage.log"

[ ! -e "$app" ] || { echo "$app ja existe. Apague a pasta para refazer."; exit 1; }
# Tem que ser este qmake6: o do sistema aponta para plugins que dependem de bibliotecas nao instaladas,
# e ai o linuxdeploy para no meio e nao copia nenhum
[ -x "$tools/qmake6" ] || { echo "Falta $tools/qmake6"; exit 1; }
export APPIMAGE_EXTRACT_AND_RUN=1 NO_STRIP=1 ARCH=x86_64 QMAKE="$tools/qmake6" EXTRA_PLATFORM_PLUGINS="libqwayland.so;libqoffscreen.so"
PATH="$tools:$PATH"
trap '[ $? -eq 0 ] || echo "O AppImage falhou. Veja $log"' EXIT

mkdir -p "$app/usr"
cp -r "$from/bin" "$from/share" "$app/usr/"
cp "$root/COPYING.md" "$app/usr/share/EclipseLauncher/LICENSE.md"
linuxdeploy-x86_64.AppImage --appdir "$app" -e "$app/usr/bin/eclipse-launcher" -d "$app/usr/share/applications/eclipse.Launcher.desktop" \
    -i "$app/usr/share/icons/hicolor/256x256/apps/eclipse.Launcher.png" >"$log" 2>&1
linuxdeploy-x86_64.AppImage --appdir "$app" --plugin qt >>"$log" 2>&1
plugins="$app/usr/plugins"
mkdir -p "$plugins/iconengines" "$plugins/wayland-graphics-integration-client"
cp /usr/lib/qt6/plugins/iconengines/libqsvgicon.so "$plugins/iconengines/"
cp /usr/lib/qt6/plugins/wayland-graphics-integration-client/*.so "$plugins/wayland-graphics-integration-client/"
linuxdeploy-x86_64.AppImage --appdir "$app" --deploy-deps-only="$plugins/iconengines" \
    --deploy-deps-only="$plugins/wayland-graphics-integration-client" >>"$log" 2>&1
# Um link nao serve: o programa procura os arquivos dele a partir do lugar de onde foi aberto
cp --remove-destination "$root/packaging/AppRun" "$app/AppRun"

for file in bin/qt.conf lib/libQt6XcbQpa.so.6 lib/libxcb-cursor.so.0 \
    plugins/platforms/libqxcb.so plugins/platforms/libqwayland.so plugins/platforms/libqoffscreen.so \
    plugins/tls/libqopensslbackend.so plugins/imageformats/libqjpeg.so plugins/imageformats/libqwebp.so \
    plugins/iconengines/libqsvgicon.so plugins/xcbglintegrations/libqxcb-glx-integration.so \
    plugins/wayland-shell-integration/libxdg-shell.so; do
    [ -e "$app/usr/$file" ] || { echo "Faltou $file no AppImage"; exit 1; }
done
appimagetool-x86_64.AppImage --no-appstream "$app" "$out" >>"$log" 2>&1
