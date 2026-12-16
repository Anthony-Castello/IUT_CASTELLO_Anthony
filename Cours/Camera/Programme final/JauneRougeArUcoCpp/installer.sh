#!/bin/sh
# Installe et compile JauneRougeArUcoCpp sur la JeVois-Pro.
# A lancer SUR LA CAMERA, depuis le dossier copié sur la partition BOOT :
#   sh <chemin de ce dossier>/installer.sh
set -e

SOURCE="$(cd "$(dirname "$0")" && pwd)"
CIBLE=/jevoispro/modules/Testing/JauneRougeArUcoCpp

echo "Source : $SOURCE"
echo "Cible  : $CIBLE"
# La compilation et l'installation dans /jevoispro demandent les droits administrateur.
if [ "$(id -u)" -ne 0 ]; then SUDO=sudo; else SUDO=; fi

$SUDO mkdir -p "$CIBLE"

# Copie les fichiers du module (sans toucher au dossier build/ déjà présent sur la caméra).
if [ "$SOURCE" = "$CIBLE" ]; then
  echo "Les fichiers sont déjà dans le dossier du module : pas de copie."
else
for f in JauneRougeArUcoCpp.C TrameRobot.H script.cfg CMakeLists.txt rebuild.sh postinst prerm \
         modinfo.html icon.png icon_bis.png screenshot1.png screenshot2.png screenshot3.png \
         screenshot4.png screenshot5.png; do
  if [ -f "$SOURCE/$f" ]; then $SUDO cp "$SOURCE/$f" "$CIBLE/"; fi
done
echo "Fichiers copiés."
fi

echo "Compilation (environ une minute)..."
cd "$CIBLE"
$SUDO sh "$CIBLE/rebuild.sh"

echo
if [ -f "$CIBLE/JauneRougeArUcoCpp.so" ]; then
  ls -l "$CIBLE/JauneRougeArUcoCpp.so"
  echo "OK : module compilé et installé. Relancer JeVois ou choisir le module dans l'interface."
else
  echo "ERREUR : JauneRougeArUcoCpp.so absent après la compilation."
  exit 1
fi
