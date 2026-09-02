#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

output_dir=${1:-/root/wildcat/ddx-phase4-results/upload-release}
requested_control=${2:-all}
source_dir=/root/wildcat/xorg-video-wildcat
build_dir=$source_dir/build-phase4-release
config_dir=$source_dir/tests/xorg
module_path=/root/wildcat/ddx-phase4-release/lib64/xorg/modules,/usr/lib64/xorg/modules
workload=$build_dir/tests/wildcat-qt6-workload
pattern=$build_dir/tests/wildcat-pattern-compare
kernel_module=${WC_KERNEL_MODULE:-/root/wildcat/6.12.101/wildcat_kms-phase4.ko}
display=:1
xorg_pid=

if test -e "$output_dir"; then
	echo "result directory already exists: $output_dir" >&2
	exit 2
fi
if pgrep -x Xorg >/dev/null; then
	echo "an Xorg process is already running; refusing to disturb it" >&2
	pgrep -a Xorg >&2
	exit 2
fi
if test -e /tmp/.X1-lock || test -S /tmp/.X11-unix/X1; then
	echo "display :1 has a stale-looking lock or socket" >&2
	exit 2
fi

mkdir -p "$output_dir"

cleanup()
{
	if test -n "$xorg_pid"; then
		kill -TERM "$xorg_pid" 2>/dev/null || true
		wait "$xorg_pid" 2>/dev/null || true
		xorg_pid=
	fi
	sync
}
trap cleanup EXIT HUP INT TERM

{
	date -Ins
	uname -a
	pkg-config --modversion xorg-server libdrm pixman-1
	qmake6 -query QT_VERSION
	x11perf -version 2>&1 | sed -n '1p'
	file /usr/bin/Xorg /usr/bin/x11perf "$workload" "$pattern" \
		/root/wildcat/ddx-phase4-release/lib64/xorg/modules/drivers/wildcat_drv.so \
		"$kernel_module"
	meson configure "$build_dir" | \
		grep -E '^(  buildtype|  optimization|  debug |  b_ndebug)'
	sha256sum "$workload" "$pattern" \
		/root/wildcat/ddx-phase4-release/lib64/xorg/modules/drivers/wildcat_drv.so \
		"$kernel_module"
} >"$output_dir/versions.txt" 2>&1

run_workload()
{
	dir=$1
	name=$2
	scene=$3
	frames=$4
	interval=$5
	startup=$6
	settle=$7

	sync
	env DISPLAY="$display" QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
		QT_AUTO_SCREEN_SCALE_FACTOR=0 taskset -c 0 "$workload" \
		--scene "$scene" --frames "$frames" --interval-ms "$interval" \
		--startup-ms "$startup" --settle-ms "$settle" \
		>"$dir/$name.txt" 2>"$dir/$name.stderr"
	grep -q '^RESULT PASS ' "$dir/$name.txt"
	expected_paints=$((frames + 1))
	if ! grep -q " frames=$frames paints=$frames " "$dir/$name.txt" &&
	   ! grep -q " frames=$frames paints=$expected_paints " "$dir/$name.txt"; then
		echo "$name: scheduled updates were coalesced" >&2
		return 1
	fi
	sync
}

run_control()
{
	name=$1
	config=$2
	dir=$output_dir/$name

	mkdir -p "$dir"
	sync
	dmesg >"$dir/dmesg.before.txt"
	taskset -c 0 Xorg "$display" -ac -noreset -nolisten tcp \
		-config "$config" -modulepath "$module_path" \
		-logfile "$dir/Xorg.log" -keeptty vt8 \
		>"$dir/Xorg.out" 2>&1 &
	xorg_pid=$!

	ready=false
	i=0
	while test "$i" -lt 150; do
		if test -S /tmp/.X11-unix/X1 && \
		   DISPLAY="$display" xdpyinfo >/dev/null 2>&1; then
			ready=true
			break
		fi
		if ! kill -0 "$xorg_pid" 2>/dev/null; then
			break
		fi
		i=$((i + 1))
		sleep 0.1
	done
	if test "$ready" != true; then
		echo "$name: Xorg did not become ready" >&2
		return 1
	fi

	DISPLAY="$display" xdpyinfo >"$dir/xdpyinfo.txt"
	DISPLAY="$display" xrandr --verbose >"$dir/xrandr.txt"
	sync
	DISPLAY="$display" taskset -c 0 "$pattern" \
		>"$dir/pattern.txt" 2>"$dir/pattern.stderr"
	grep -q '^PASS:' "$dir/pattern.txt"
	sync

	# This correctness pass preserves the Phase 2 scheduling and exercises
	# 4x4 through 512x512 plus periodic full-window updates.
	run_workload "$dir" correctness-dirty dirty 90 8 150 200

	for scene in dirty full all; do
		run_workload "$dir" "qt6-$scene-warmup" "$scene" 90 1 0 0
		sample=1
		while test "$sample" -le 7; do
			run_workload "$dir" "qt6-$scene-sample$sample" \
				"$scene" 180 1 0 0
			sample=$((sample + 1))
		done
	done

	sync
	DISPLAY="$display" taskset -c 0 x11perf -repeat 7 -time 1 \
		-rect10 -rect100 -rect500 \
		-copywinwin10 -copywinwin100 -copywinwin500 \
		-putimage10 -putimage100 -putimage500 \
		-shmput10 -shmput100 -shmput500 \
		-comppixwin10 -comppixwin100 -comppixwin500 \
		>"$dir/x11perf.raw.txt" 2>"$dir/x11perf.stderr"
	sync

	kill -TERM "$xorg_pid"
	wait "$xorg_pid"
	xorg_pid=
	test ! -e /tmp/.X1-lock
	test ! -S /tmp/.X11-unix/X1
	grep -q 'Server terminated successfully (0)' "$dir/Xorg.log"
	grep -q 'failures=0' "$dir/Xorg.log"
	if test "$name" = wildcat-exa-upload-release; then
		grep -Eq 'EXA Upload: calls=[1-9][0-9]* hw=[1-9][0-9]* sw=[0-9]+ bytes=[1-9][0-9]* failures=0 timeouts=0 disable-errno=0' \
			"$dir/Xorg.log"
	fi
	dmesg >"$dir/dmesg.after.txt"
	diff -u "$dir/dmesg.before.txt" "$dir/dmesg.after.txt" \
		>"$dir/dmesg.diff.txt" || true
	if grep -Eiq 'BUG:|WARNING:|Oops:|Call Trace:|engine.*(timeout|wedg)|DMA.*timeout' \
		"$dir/dmesg.diff.txt"; then
		echo "$name: new kernel warning detected" >&2
		return 1
	fi
	if fuser /dev/dri/card0 >"$dir/card0.users.txt" 2>&1; then
		echo "$name: card0 still has users after Xorg exit" >&2
		return 1
	fi
	echo PASS >"$dir/status.txt"
	sync
}

run_requested_control()
{
	name=$1
	config=$2

	if test "$requested_control" = all || test "$requested_control" = "$name"; then
		run_control "$name" "$config"
	fi
}

case "$requested_control" in
all|wildcat-noaccel-release|wildcat-exa-none-release|wildcat-exa-upload-release|wildcat-exa-solid-release|wildcat-exa-copy-release)
	;;
*)
	echo "unknown control: $requested_control" >&2
	exit 2
	;;
esac

run_requested_control wildcat-noaccel-release \
	"$config_dir/xorg.conf.noaccel-release"
run_requested_control wildcat-exa-none-release \
	"$config_dir/xorg.conf.exa-none-release"
run_requested_control wildcat-exa-upload-release \
	"$config_dir/xorg.conf.exa-upload-release"
run_requested_control wildcat-exa-solid-release \
	"$config_dir/xorg.conf.exa-solid-release"
run_requested_control wildcat-exa-copy-release \
	"$config_dir/xorg.conf.exa-copy-release"

trap - EXIT HUP INT TERM
sync
echo "Phase 4 release comparison: PASS"
