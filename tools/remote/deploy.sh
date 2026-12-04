#!/bin/bash
# Build one target and push its binary to the running LiberNT box (no SD reflash).
#   deploy.sh <ninja-target> <path-in-build-dir> <box-dest-dir> [--reboot]
# e.g. deploy.sh rk3328hdmi drivers/wdm/audio/drivers/rk3328hdmi/rk3328hdmi.sys 'C:\Windows\system32\drivers' --reboot
# Env: H96_IP (box address, default 192.168.70.46), H96_BUILD (build dir).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
build=${H96_BUILD:-$here/../../output-Clang-arm64-debug}
target=$1; rel=$2; dest=$3; reboot=${4:-}
file=$(basename "$rel")
export H96_IP=${H96_IP:-192.168.70.46}
mac_ip=$(ipconfig getifaddr en0)

ninja -C "$build" "$target" | tail -2
root=${TMPDIR:-/tmp}/h96ftp; mkdir -p "$root"
cp "$build/$rel" "$root/$file"
pkill -f "ftpd.py" 2>/dev/null || true; sleep 0.3
(python3 -I "$here/ftpd.py" "$root" 21 >"$root/ftpd.log" 2>&1 &); sleep 1
python3 -I "$here/tn.py" \
	'cd /d C:\Windows\Temp' \
	"(echo user a b& echo binary& echo get $file& echo quit)> dep.txt" \
	"ftp -n $mac_ip < dep.txt" \
	"dir $file" \
	"move /y \"$dest\\$file\" \"$dest\\$file.old\"" \
	"copy /y $file \"$dest\\$file\"" \
	"dir \"$dest\\$file*\""
if [ "$reboot" = "--reboot" ]; then
	python3 -I "$here/tn.py" 'shutdown /r /t 0' || true
fi
