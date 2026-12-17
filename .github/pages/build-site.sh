#!/bin/sh
# Assemble le site GitHub Pages : les pages du dépôt, ESP Web Tools (copié, rien n'est chargé d'un CDN) et les
# firmwares compilés par build-firmware.sh avec leurs manifestes.
# Usage : build-site.sh <dossier de sortie> [dossier des firmwares]
#   Le dossier des firmwares contient un sous-dossier par env (factory.bin, firmware.bin, meta.json). S'il est absent
#   ou vide, la page « Flasher » l'indique au lieu de proposer des boutons.
# Variables : EWT_DIR = dossier déjà extrait d'ESP Web Tools (dist/web) au lieu de le télécharger avec npm (tests),
#             EWT_VERSION (défaut 10), BUILD_SHA (défaut : git rev-parse HEAD).
set -eu
[ "$#" -ge 1 ] || { echo "Usage : $0 <dossier de sortie> [dossier des firmwares]" >&2; exit 2; }
OUT="$1"; FWDIR="${2:-}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SHA="${BUILD_SHA:-$(git -C "${ROOT}" rev-parse HEAD 2>/dev/null || echo inconnu)}"
SHORT="$(printf '%s' "${SHA}" | cut -c1-7)"

rm -rf "${OUT}"; mkdir -p "${OUT}/vendor"
cd "${ROOT}"
# Pages du site (les sous-projets ne sont pas publiés, seulement décrits et liés)
for F in index.html liens.html outils.html projets.html flasher.html kiosk.js; do
  [ -r "${F}" ] || { echo "Fichier manquant : ${F}" >&2; exit 1; }
  cp "${F}" "${OUT}/"
done
cp -R vendor/leaflet "${OUT}/vendor/leaflet"
# Cockpit esp-tracker autonome (PWA : le navigateur lit le port USB de la carte)
sh esp-tracker/webapp/build.sh "${OUT}/cockpit"
: > "${OUT}/.nojekyll"

# ESP Web Tools (Apache-2.0)
DEST="${OUT}/vendor/esp-web-tools"; mkdir -p "${DEST}"
if [ -n "${EWT_DIR:-}" ]; then
  cp -R "${EWT_DIR}/." "${DEST}/"
else
  TMP="$(mktemp -d)"; trap 'rm -rf "${TMP}"' EXIT
  (cd "${TMP}" && npm pack "esp-web-tools@${EWT_VERSION:-10}" --silent >/dev/null && tar xzf esp-web-tools-*.tgz)
  cp -R "${TMP}/package/dist/web/." "${DEST}/"
  cp "${TMP}/package/LICENSE" "${DEST}/LICENSE"
  sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' "${TMP}/package/package.json" | head -1 > "${DEST}/VERSION"
fi
[ -r "${DEST}/install-button.js" ] || { echo "ESP Web Tools : install-button.js absent" >&2; exit 1; }

# Firmwares, manifestes et index
mkdir -p "${OUT}/firmware"
python3 - "${OUT}/firmware" "${FWDIR}" "${SHORT}" <<'PY'
import hashlib, json, os, shutil, sys, datetime
out, src, short = sys.argv[1:4]
boards = []
if src and os.path.isdir(src):
    order = ["esp32c3", "esp32s2", "esp32", "ttgo_ts", "thmi"]
    for env in sorted(os.listdir(src), key=lambda e: (order.index(e) if e in order else 99, e)):
        d = os.path.join(src, env)
        mp = os.path.join(d, "meta.json")
        if not os.path.isfile(mp):
            continue
        meta = json.load(open(mp))
        dst = os.path.join(out, env)
        os.makedirs(dst, exist_ok=True)
        # morceaux séparés (ils gardent les réglages de la carte) ; sinon, ancienne forme : l'image complète
        parts = meta.get("parts") or [{"path": "factory.bin", "offset": 0}]
        for f in set(["factory.bin", "firmware.bin"] + [p["path"] for p in parts]):
            shutil.copy(os.path.join(d, f), os.path.join(dst, f))
        version = meta["version"] if "+" in meta["version"] else "%s+%s" % (meta["version"], short)
        app = open(os.path.join(dst, "firmware.bin"), "rb").read()
        manifest = {
            "name": ("esp-tracker display (%s)" if env == "thmi" else "esp-tracker (%s)") % env,
            "version": version,
            # mise à jour par la carte elle-même (T-HMI : Réglages, console UPDATE) ; ESP Web Tools l'ignore
            "ota": {"path": "firmware.bin", "md5": hashlib.md5(app).hexdigest(), "size": len(app)},
            "new_install_prompt_erase": True,
            # chaque morceau à son adresse : la NVS (0x9000-0xDFFF : UID, Wi-Fi, calibration) n'est pas écrite ;
            # le flasher propose quand même « Effacer » pour repartir de zéro
            "builds": [{"chipFamily": meta["family"], "parts": parts}],
        }
        json.dump(manifest, open(os.path.join(dst, "manifest.json"), "w"), indent=2)
        boards.append({"env": env, "chip": meta["chip"], "family": meta["family"], "version": version,
                       "size": meta["size"], "sha256": meta["sha256"],
                       "manifest": "firmware/%s/manifest.json" % env,
                       "factory": "firmware/%s/factory.bin" % env,
                       "app": "firmware/%s/firmware.bin" % env})
index = {"built": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"), "commit": short, "boards": boards}
json.dump(index, open(os.path.join(out, "index.json"), "w"), indent=2)
print("%d firmware(s) publié(s)" % len(boards), file=sys.stderr)
PY
echo "Site prêt dans ${OUT}" >&2
