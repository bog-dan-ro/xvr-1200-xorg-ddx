#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

output_dir=${1:-/root/wildcat/ddx-phase4-results/complex-release}
requested_control=${2:-all}
requested_scene=${3:-all}
xorg_binary=${WC_XORG_BINARY:-Xorg}
source_dir=${WC_SOURCE_DIR:-/root/wildcat/xorg-video-wildcat}
build_dir=${WC_BUILD_DIR:-$source_dir/build-phase4-release}
config_dir=${WC_CONFIG_DIR:-$source_dir/tests/xorg}
module_path=${WC_MODULE_PATH:-/root/wildcat/ddx-phase4-release/lib64/xorg/modules,/usr/lib64/xorg/modules}
workload=${WC_COMPLEX_WORKLOAD:-$build_dir/tests/wildcat-qt6-complex-workload}
pattern=${WC_PATTERN_PROBE:-$build_dir/tests/wildcat-pattern-compare}
dri3_probe=${WC_DRI3_PROBE:-}
present_probe=${WC_PRESENT_PROBE:-}
run_x11perf=${WC_RUN_X11PERF:-true}
driver_module=${WC_DDX_MODULE:-/root/wildcat/ddx-phase4-release/lib64/xorg/modules/drivers/wildcat_drv.so}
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

case "$requested_scene" in
all|combined|widgets|model-scroll|graphics-scroll|resize)
	;;
*)
	echo "unknown scene: $requested_scene" >&2
	exit 2
	;;
esac

case "$run_x11perf" in
true|false)
	;;
*)
	echo "WC_RUN_X11PERF must be true or false" >&2
	exit 2
	;;
esac

case "$requested_control" in
all|wildcat-noaccel-release|wildcat-exa-none-release|wildcat-exa-upload-release|wildcat-exa-solid-release|wildcat-exa-copy-release|wildcat-exa-release|wildcat-exa-pixmaps-release|wildcat-exa-present-release|wildcat-exa-cursor-release)
	;;
*)
	echo "unknown control: $requested_control" >&2
	exit 2
	;;
esac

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
	file "$xorg_binary" /usr/bin/x11perf "$workload" "$pattern" \
		"$driver_module" \
		"$kernel_module"
	meson configure "$build_dir" | \
		grep -E '^(  buildtype|  optimization|  debug |  b_ndebug)'
	sha256sum "$workload" "$pattern" \
		"$driver_module" \
		"$kernel_module"
	if test -n "$present_probe"; then
		file "$present_probe"
		sha256sum "$present_probe"
	fi
} >"$output_dir/versions.txt" 2>&1

run_scene()
{
	dir=$1
	scene=$2
	steps=$3

	if test "$requested_scene" != all && \
	   test "$requested_scene" != "$scene" && \
	   ! { test "$requested_scene" = combined && test "$scene" = all; }; then
		return
	fi
	sync
	env DISPLAY="$display" QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
		QT_AUTO_SCREEN_SCALE_FACTOR=0 taskset -c 0 "$workload" \
		--scene "$scene" --steps "$steps" --samples 7 \
		--interval-ms 1 --startup-ms 150 --settle-ms 25 \
		>"$dir/qt6-complex-$scene.txt" \
		2>"$dir/qt6-complex-$scene.stderr"
	grep -q "^RESULT PASS scene=$scene samples=7 " \
		"$dir/qt6-complex-$scene.txt"
	test "$(grep -c "^SAMPLE scene=$scene " \
		"$dir/qt6-complex-$scene.txt")" -eq 7
	if test "$scene" = graphics-scroll || test "$scene" = all; then
		grep -q ' graphics_items=100000 ' \
			"$dir/qt6-complex-$scene.txt"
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
	taskset -c 0 "$xorg_binary" "$display" -ac -noreset -nolisten tcp \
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
	if test -n "$dri3_probe"; then
		DISPLAY="$display" taskset -c 0 "$dri3_probe" \
			>"$dir/dri3-prime.txt" 2>"$dir/dri3-prime.stderr"
		grep -q '^PASS:' "$dir/dri3-prime.txt"
	fi
	if test -n "$present_probe"; then
		DISPLAY="$display" taskset -c 0 "$present_probe" \
			>"$dir/present-copy.txt" 2>"$dir/present-copy.stderr"
		grep -q '^PASS:' "$dir/present-copy.txt"
	fi

	run_scene "$dir" widgets 30
	run_scene "$dir" model-scroll 30
	run_scene "$dir" graphics-scroll 4
	run_scene "$dir" resize 24
	run_scene "$dir" all 16

	if test "$run_x11perf" = true; then
		sync
		DISPLAY="$display" taskset -c 0 x11perf -repeat 7 -time 1 \
			-rect10 -rect100 -rect500 \
			-copywinwin10 -copywinwin100 -copywinwin500 \
			-putimage10 -putimage100 -putimage500 \
			-shmput10 -shmput100 -shmput500 \
			-comppixwin10 -comppixwin100 -comppixwin500 \
			>"$dir/x11perf.raw.txt" 2>"$dir/x11perf.stderr"
		sync
	fi

	sync
	kill -TERM "$xorg_pid"
	wait "$xorg_pid"
	xorg_pid=
	test ! -e /tmp/.X1-lock
	test ! -S /tmp/.X11-unix/X1
	grep -q 'Server terminated successfully (0)' "$dir/Xorg.log"
	grep -q 'failures=0' "$dir/Xorg.log"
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
run_requested_control wildcat-exa-release \
	"$config_dir/xorg.conf.exa-release"
run_requested_control wildcat-exa-pixmaps-release \
	"$config_dir/xorg.conf.exa-pixmaps-release"
run_requested_control wildcat-exa-present-release \
	"$config_dir/xorg.conf.exa-present-release"
run_requested_control wildcat-exa-cursor-release \
	"$config_dir/xorg.conf.exa-cursor-release"

trap - EXIT HUP INT TERM
sync
echo "Phase 4 complex Qt6 release comparison: PASS"
