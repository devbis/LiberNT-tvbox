#!/bin/bash
# Generates the H.264 test streams (Annex-B) and the reference NV12 output (cropped, display order).
# Needs ffmpeg with libx264. Run from any directory. Env: FFMPEG (default ffmpeg).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$here/streams
ref=${REFDIR:-$here/ref}   # reference NV12 files are large and not committed (see .gitignore)
FF=${FFMPEG:-ffmpeg}
mkdir -p "$out" "$ref"

gen() { # name size frames x264-args...
	name=$1; size=$2; n=$3; shift 3
	$FF -y -v error -f lavfi -i "testsrc2=size=$size:rate=30" -frames:v "$n" -pix_fmt yuv420p \
		-c:v libx264 -profile:v high "$@" -f h264 "$out/$name.h264"
	$FF -y -v error -i "$out/$name.h264" -pix_fmt nv12 -f rawvideo "$ref/$name.nv12"
	# expectation line for the host unit test: name width height profile level refs frames picture-types(display order)
	PROBE=${FFPROBE:-ffprobe}
	st=$($PROBE -v error -select_streams v:0 -show_entries stream=profile,level,width,height,refs \
		-of default=nw=1:nk=0 "$out/$name.h264" | sort | tr '\n' ' ')
	types=$($PROBE -v error -select_streams v:0 -show_entries frame=pict_type -of csv=p=0 "$out/$name.h264" | tr -d '\n,')
	echo "$name $st types=$types" >> "$out/expected.txt"
}
: > "$out/expected.txt"

for s in 320x240 1280x720; do
	if [ $s = 320x240 ]; then n=30; t=s; else n=10; t=h; fi
	# (a) intra only
	gen a_${t}_intra $s $n -x264-params keyint=1 -bf 0 -refs 1
	# (b) IPPP, 1 reference
	gen b_${t}_p1 $s $n -bf 0 -refs 1 -x264-params keyint=250:scenecut=0
	# (c) IPPP, 4 references
	gen c_${t}_p4 $s $n -bf 0 -refs 4 -x264-params keyint=250:scenecut=0
	# (d) B frames, no pyramid
	gen d_${t}_b2 $s $n -bf 2 -b_strategy 0 -b-pyramid none -refs 3 -x264-params keyint=250:scenecut=0
	# (e) High profile defaults: b-pyramid, weighted prediction, 8x8 transform, CABAC
	gen e_${t}_hi $s $n -bf 3 -b_strategy 0 -b-pyramid normal -refs 4 -weightp 2 -x264-params keyint=250:scenecut=0:8x8dct=1
done
# CAVLC entropy coding (the block supports it)
gen f_s_cavlc 320x240 30 -bf 2 -refs 3 -x264-params cabac=0:keyint=250:scenecut=0
# custom scaling matrices (SPS/PPS scaling lists), frame cropping (322x178 is not a multiple of 16), 4:0:0
gen g_s_cqm 320x240 10 -bf 2 -refs 3 -x264-params cqm=jvt:keyint=250:scenecut=0
gen i_c_crop 322x178 10 -bf 2 -refs 3 -x264-params keyint=250:scenecut=0
ls -l "$out"
