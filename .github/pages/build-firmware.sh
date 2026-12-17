#!/bin/sh
# Compile un firmware esp-tracker. Garde les morceaux séparés (bootloader, partitions, boot_app0, application),
# que le flasher écrit chacun à son adresse : la zone des réglages (NVS, 0x9000-0xDFFF : UID, Wi-Fi, calibration)
# n'est pas touchée. Fait aussi une image « d'usine » (tout dans un fichier à écrire à l'adresse 0, les trous remplis
# de 0xFF : elle efface donc les réglages), pour qui flashe à la main en repartant de zéro.
# Usage : build-firmware.sh <env PlatformIO> <dossier de sortie>
#   env : esp32c3, esp32s2, esp32, ttgo_ts (tracker, esp-tracker/firmware) ou thmi (écran, esp-tracker/display)
# Écrit dans le dossier de sortie : bootloader.bin, partitions.bin, boot_app0.bin, firmware.bin (application,
# adresse 0x10000), factory.bin et meta.json (avec les adresses des morceaux).
# Variables : SKIP_PIO=1 pour ne pas relancer la compilation (les .bin de .pio/build/<env> existent déjà ; sert aux
#             tests du script), PIO_HOME (défaut ~/.platformio), ESPTOOL (défaut : celui de PlatformIO).
set -eu
[ "$#" -eq 2 ] || { echo "Usage : $0 <env> <dossier de sortie>" >&2; exit 2; }
ENV="$1"; OUT="$2"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
FW="${ROOT}/esp-tracker/firmware"
[ "${ENV}" = "thmi" ] && FW="${ROOT}/esp-tracker/display"

# puce, adresse du bootloader (0 sur les puces RISC-V, 0x1000 sur les autres), nom de famille d'ESP Web Tools
case "${ENV}" in
  esp32c3)       CHIP=esp32c3; BOOT=0x0;    FAMILY="ESP32-C3" ;;
  esp32s2)       CHIP=esp32s2; BOOT=0x1000; FAMILY="ESP32-S2" ;;
  esp32|ttgo_ts) CHIP=esp32;   BOOT=0x1000; FAMILY="ESP32" ;;
  thmi)          CHIP=esp32s3; BOOT=0x0;    FAMILY="ESP32-S3" ;;
  *) echo "Environnement inconnu : ${ENV}" >&2; exit 2 ;;
esac

# version de compilation : le commit (comme le site, build-site.sh), pour que la carte sache si une plus récente existe
SHORT="$(printf '%s' "${GITHUB_SHA:-$(git -C "${ROOT}" rev-parse HEAD 2>/dev/null || echo dev)}" | cut -c1-7)"
[ "${SKIP_PIO:-0}" = "1" ] || (cd "${FW}" && PLATFORMIO_BUILD_FLAGS="-DFW_BUILD=\\\"${SHORT}\\\"" pio run -e "${ENV}")

B="${FW}/.pio/build/${ENV}"
PIO_HOME="${PIO_HOME:-${HOME}/.platformio}"
BOOTAPP="${PIO_HOME}/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin"
[ -n "${BOOTAPP_FILE:-}" ] && BOOTAPP="${BOOTAPP_FILE}"
for F in "${B}/bootloader.bin" "${B}/partitions.bin" "${B}/firmware.bin" "${BOOTAPP}"; do
  [ -r "${F}" ] || { echo "Fichier manquant : ${F}" >&2; exit 1; }
done

mkdir -p "${OUT}"
if [ -n "${ESPTOOL:-}" ]; then set -- ${ESPTOOL}; else set -- python3 "${PIO_HOME}/packages/tool-esptoolpy/esptool.py"; fi
"$@" --chip "${CHIP}" merge_bin -o "${OUT}/factory.bin" \
  "${BOOT}" "${B}/bootloader.bin" 0x8000 "${B}/partitions.bin" 0xe000 "${BOOTAPP}" 0x10000 "${B}/firmware.bin"
cp "${B}/firmware.bin" "${OUT}/firmware.bin"
cp "${B}/bootloader.bin" "${OUT}/bootloader.bin"
cp "${B}/partitions.bin" "${OUT}/partitions.bin"
cp "${BOOTAPP}" "${OUT}/boot_app0.bin"

VERSION="$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' "${FW}/include/board.h")+${SHORT}"
SIZE="$(wc -c < "${OUT}/factory.bin" | tr -d ' ')"
SHA="$(sha256sum "${OUT}/factory.bin" | cut -d' ' -f1)"
printf '{"env":"%s","chip":"%s","family":"%s","version":"%s","size":%s,"sha256":"%s","parts":[{"path":"bootloader.bin","offset":%d},{"path":"partitions.bin","offset":32768},{"path":"boot_app0.bin","offset":57344},{"path":"firmware.bin","offset":65536}]}\n' \
  "${ENV}" "${CHIP}" "${FAMILY}" "${VERSION}" "${SIZE}" "${SHA}" "$((BOOT))" > "${OUT}/meta.json"
echo "${ENV} : ${OUT}/factory.bin (${SIZE} octets, version ${VERSION})" >&2
