#!/bin/bash
# Generates the HEVC test streams (Annex-B) and the reference NV12 output (cropped, display order).
# Needs ffmpeg with libx265. Run from any directory. Env: FFMPEG (default ffmpeg), FFPROBE (default ffprobe).
# Streams: <letter>_<s|h|c>_<name>.h265, s = 320x240 x 30 frames, h = 1280x720 x 10 frames, c = cropped 322x178 x 10.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$here/streams
ref=${REFDIR:-$here/ref}   # reference NV12 files are large and not committed (see .gitignore)
FF=${FFMPEG:-ffmpeg}
PROBE=${FFPROBE:-ffprobe}
mkdir -p "$out" "$ref"

gen() { # name size frames x265-params
	name=$1; size=$2; n=$3; params=$4
	$FF -y -v error -f lavfi -i "testsrc2=size=$size:rate=30" -frames:v "$n" -pix_fmt yuv420p \
		-c:v libx265 -x265-params "$params:log-level=error" -f hevc "$out/$name.h265"
	$FF -y -v error -i "$out/$name.h265" -pix_fmt nv12 -f rawvideo "$ref/$name.nv12"
	# expectation line for the host unit test: name width height profile level picture-types(display order)
	st=$($PROBE -v error -select_streams v:0 -show_entries stream=profile,level,width,height \
		-of default=nw=1:nk=0 "$out/$name.h265" | sort | tr '\n' ' ')
	types=$($PROBE -v error -select_streams v:0 -show_entries frame=pict_type -of csv=p=0 "$out/$name.h265" | tr -d '\n,')
	echo "$name $st types=$types" >> "$out/expected_hevc.txt"
}
: > "$out/expected_hevc.txt"

COMMON=keyint=250:scenecut=0:repeat-headers=1
for s in 320x240 1280x720; do
	if [ $s = 320x240 ]; then n=30; t=s; else n=10; t=h; fi
	# (a) intra only
	gen a_${t}_intra $s $n "keyint=1:bframes=0:repeat-headers=1"
	# (b) IPPP, 1 reference
	gen b_${t}_p1 $s $n "bframes=0:ref=1:$COMMON"
	# (c) IPPP, 4 references
	gen c_${t}_p4 $s $n "bframes=0:ref=4:$COMMON"
	# (d) B frames, no pyramid
	gen d_${t}_b2 $s $n "bframes=2:b-adapt=0:b-pyramid=0:ref=3:$COMMON"
	# (e) default tools: b-pyramid, weighted prediction, SAO, AMP, temporal MVP
	gen e_${t}_hi $s $n "bframes=4:b-pyramid=1:ref=4:weightp=1:weightb=1:sao=1:amp=1:temporal-mvp=1:$COMMON"
done
# (f) scaling lists (default lists signalled through scaling_list_enabled_flag)
gen f_s_scal 320x240 30 "scaling-list=default:bframes=2:ref=3:$COMMON"
# (g) tiles: libx265 ignores tiles=..., so there is no tile stream (tile code paths are untested on hardware)
# (i) cropped odd size (322x178 is not a multiple of the minimum CU size 8)
gen i_c_crop 322x178 10 "bframes=2:ref=3:$COMMON"
# (j) multiple slices per picture
gen j_s_slices 320x240 30 "slices=4:bframes=2:ref=3:$COMMON"
# streams the decoder must reject (no reference output): 10-bit and 4:2:2
for v in "10bit yuv420p10le" "422 yuv422p"; do
	set -- $v
	$FF -y -v error -f lavfi -i "testsrc2=size=320x240:rate=30" -frames:v 3 -pix_fmt "$2" \
		-c:v libx265 -x265-params "log-level=error" -f hevc "$out/x_s_$1.h265"
done
ls -l "$out"/*.h265
