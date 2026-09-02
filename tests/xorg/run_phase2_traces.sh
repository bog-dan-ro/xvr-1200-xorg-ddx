#!/bin/sh
set -eu

output_dir=${1:-/root/wildcat/ddx-phase2}
display_real=:1
display_fake=:9
module_path=/root/wildcat/ddx-install/lib64/xorg/modules,/usr/lib64/xorg/modules
config=/root/wildcat/xorg-video-wildcat/tests/xorg/xorg.conf.noaccel
workload=/root/wildcat/xorg-video-wildcat/build/tests/wildcat-qt6-workload
parser=/root/wildcat/xorg-video-wildcat/tools/xtrace_hist.py
x11trace=/root/wildcat/tools/xtrace-install/bin/x11trace

mkdir -p "$output_dir/raw" "$output_dir/parsed" "$output_dir/inventory"

if pgrep -x Xorg >/dev/null; then
	echo "an Xorg process is already running; refusing to disturb it" >&2
	pgrep -a Xorg >&2
	exit 2
fi
if test -e /tmp/.X1-lock || test -S /tmp/.X11-unix/X1; then
	echo "display :1 has a stale-looking lock or socket; inspect it manually" >&2
	exit 2
fi

{
	date -Ins
	uname -a
	pkg-config --modversion xorg-server libdrm pixman-1
	qmake6 -query QT_VERSION
	"$x11trace" --help 2>&1 | sed -n '1p'
	x11perf -version 2>&1 | sed -n '1p'
	xrestop --version 2>&1 | sed -n '1p'
	sha256sum "$workload" "$parser" "$x11trace"
} >"$output_dir/versions.txt"

sync
dmesg >"$output_dir/dmesg.before.txt"
Xorg "$display_real" -ac -noreset -nolisten tcp -config "$config" \
	-modulepath "$module_path" -logfile "$output_dir/Xorg.log" -keeptty vt8 \
	>"$output_dir/Xorg.out" 2>&1 &
xorg_pid=$!

cleanup()
{
	kill -TERM "$xorg_pid" 2>/dev/null || true
	wait "$xorg_pid" 2>/dev/null || true
}
trap cleanup EXIT HUP INT TERM

ready=false
i=0
while test "$i" -lt 100; do
	if test -S /tmp/.X11-unix/X1 && DISPLAY="$display_real" xdpyinfo >/dev/null 2>&1; then
		ready=true
		break
	fi
	i=$((i + 1))
	sleep 0.1
done
if test "$ready" != true; then
	echo "Xorg :1 did not become ready" >&2
	exit 1
fi

DISPLAY="$display_real" xdpyinfo >"$output_dir/inventory/xdpyinfo.txt"
DISPLAY="$display_real" xdpyinfo -queryExtensions \
	>"$output_dir/inventory/xdpyinfo.extensions.txt"
DISPLAY="$display_real" xdpyinfo -ext MIT-SHM \
	>"$output_dir/inventory/xdpyinfo.mitshm.txt"
DISPLAY="$display_real" xrandr --verbose >"$output_dir/inventory/xrandr.txt"
DISPLAY="$display_real" xvinfo >"$output_dir/inventory/xvinfo.txt"

run_trace()
{
	name=$1
	shift
	raw="$output_dir/raw/$name.raw"
	stdout="$output_dir/raw/$name.stdout"
	stderr="$output_dir/raw/$name.stderr"
	command_file="$output_dir/raw/$name.command"

	printf '%s\n' "$*" >"$command_file"
	sync
	"$x11trace" -n -d "$display_real" -D "$display_fake" \
		--relative-timestamps -o "$raw" -- "$@" \
		>"$stdout" 2>"$stderr"
	python3 "$parser" "$raw" --json "$output_dir/parsed/$name.json" \
		--tsv "$output_dir/parsed/$name.tsv"
}

for scene in dirty full fill-copy text composite all; do
	run_trace "qt6_${scene}_shm" env \
		QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
		QT_AUTO_SCREEN_SCALE_FACTOR=0 \
		"$workload" --scene "$scene" --frames 90 --interval-ms 8
	run_trace "qt6_${scene}_no_shm" env \
		QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
		QT_AUTO_SCREEN_SCALE_FACTOR=0 QT_X11_NO_MITSHM=1 \
		QT_XCB_NO_MITSHM=1 \
		"$workload" --scene "$scene" --frames 90 --interval-ms 8
done

run_trace probe_rect100 env DISPLAY="$display_fake" \
	x11perf -repeat 1 -reps 100 -rect100
run_trace probe_copy100 env DISPLAY="$display_fake" \
	x11perf -repeat 1 -reps 100 -copywinwin100
run_trace probe_putimage100 env DISPLAY="$display_fake" \
	x11perf -repeat 1 -reps 100 -putimage100
run_trace probe_shmput100 env DISPLAY="$display_fake" \
	x11perf -repeat 1 -reps 100 -shmput100
run_trace probe_composite100 env DISPLAY="$display_fake" \
	x11perf -repeat 1 -reps 100 -comppixwin100

sync
DISPLAY="$display_real" x11perf -repeat 3 -time 3 \
	-rect10 -rect100 -rect500 \
	-copywinwin10 -copywinwin100 -copywinwin500 \
	-putimage10 -putimage100 -putimage500 \
	-shmput10 -shmput100 -shmput500 \
	-comppixwin10 -comppixwin100 -comppixwin500 \
	>"$output_dir/inventory/x11perf.smoke.txt" 2>&1

sync
DISPLAY="$display_real" xrestop -b -t 1 -m 9 \
	>"$output_dir/inventory/xrestop.lifecycle.txt" 2>&1 &
xrestop_pid=$!
env DISPLAY="$display_real" QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
	QT_AUTO_SCREEN_SCALE_FACTOR=0 \
	"$workload" --scene all --frames 360 --interval-ms 16 \
	>"$output_dir/inventory/xrestop.workload.txt" 2>&1
wait "$xrestop_pid"

kill -TERM "$xorg_pid"
wait "$xorg_pid"
trap - EXIT HUP INT TERM
dmesg >"$output_dir/dmesg.after.txt"
diff -u "$output_dir/dmesg.before.txt" "$output_dir/dmesg.after.txt" \
	>"$output_dir/dmesg.diff.txt" || true

if fuser /dev/dri/card0 >"$output_dir/card0.users.txt" 2>&1; then
	echo "card0 still has users after Xorg exit" >&2
	exit 1
fi
sync
