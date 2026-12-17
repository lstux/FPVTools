#!/bin/sh
# Builds the stand-alone cockpit web app (installable PWA) into <out>:
#   the backend's page and static files, with static/station.js replaced by station-local.js (USB from the browser),
#   plus the manifest, icons, service worker and the WebUSB serial drivers of ESP Web Tools.
# Usage: esp-tracker/webapp/build.sh <out dir>          (then serve <out> over https, or http://localhost)
set -eu
[ "$#" -eq 1 ] || { echo "Usage: $0 <out dir>" >&2; exit 2; }
OUT="$1"
HERE="$(cd "$(dirname "$0")" && pwd)"
STATIC="${HERE}/../backend/esptracker/static"

rm -rf "${OUT}"; mkdir -p "${OUT}"
cp -R "${STATIC}" "${OUT}/static"
rm -f "${OUT}/static/index.html"; find "${OUT}/static" -name "__pycache__" -prune -exec rm -rf {} +
cp "${HERE}/station-local.js" "${OUT}/static/station.js"
cp "${HERE}/flightlog.js" "${OUT}/static/flightlog.js"
mkdir -p "${OUT}/static/vendor"
cp -R "${HERE}/vendor/esp-usb-serial" "${OUT}/static/vendor/"
cp "${HERE}/manifest.webmanifest" "${HERE}/icon.svg" "${HERE}/icon-192.png" "${HERE}/icon-512.png" "${OUT}/"

# index.html: same page as the backend's, with the PWA bits where the <!--pwa--> marker is
grep -q '<!--pwa-->' "${STATIC}/../static/index.html" || { echo "marker <!--pwa--> missing in index.html" >&2; exit 1; }
PWA='<script src="static/flightlog.js"></script><link rel="manifest" href="manifest.webmanifest"><link rel="icon" href="icon.svg"><link rel="apple-touch-icon" href="icon-192.png"><meta name="mobile-web-app-capable" content="yes"><script>if("serviceWorker" in navigator)addEventListener("load",function(){navigator.serviceWorker.register("sw.js").catch(function(){})});</script>'
sed "s#<!--pwa-->#${PWA}#" "${STATIC}/index.html" | sed 's#<title>ESP Tracker ground station</title>#<title>ESP Tracker cockpit</title>#' > "${OUT}/index.html"

# service worker: every file of the app, and a version that changes with the content
FILES="$(cd "${OUT}" && find . -type f ! -name sw.js | sed 's#^\./##' | sort)"
LIST="$(printf '%s\n' "./" ${FILES} | sed 's/.*/"&"/' | paste -sd, -)"
VER="$(cd "${OUT}" && cat ${FILES} | sha256sum | cut -c1-12)"
sed -e "s#__VERSION__#${VER}#" -e "s#__PRECACHE__#[${LIST}]#" "${HERE}/sw.js" > "${OUT}/sw.js"
echo "web app built in ${OUT} (version ${VER})" >&2
