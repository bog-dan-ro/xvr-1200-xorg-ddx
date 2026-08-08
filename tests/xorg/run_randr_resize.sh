#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

result_dir=${1:-/root/wildcat/ddx-phase4-results/randr-resize-release}
xorg_binary=${WC_XORG_BINARY:-Xorg}
source_dir=${WC_SOURCE_DIR:-/root/wildcat/ddx-xorg-21.1.24-audit-src}
build_dir=${WC_BUILD_DIR:-/root/wildcat/ddx-xorg-21.1.24-audit-build}
module_path=${WC_MODULE_PATH:-/root/wildcat/ddx-xorg-21.1.24-audit-stage/usr/local/lib64/xorg/modules,/usr/lib64/xorg/modules}
oracle=${WC_RESIZE_ORACLE:-$build_dir/tests/wildcat-randr-resize}
pattern=${WC_PATTERN_PROBE:-$build_dir/tests/wildcat-pattern-compare}
display=:1
xorg_pid=

if test -e "$result_dir"; then
	echo "result directory already exists: $result_dir" >&2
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

mkdir -p "$result_dir"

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

sync
{
	date -Ins
	uname -a
	"$xorg_binary" -version 2>&1 | head -8
	pkg-config --modversion xorg-server libdrm xrandr
	file "$oracle" "$pattern" \
		"${module_path%%,*}/drivers/wildcat_drv.so"
	meson configure "$build_dir" | \
		grep -E '^(  buildtype|  optimization|  debug |  b_ndebug|  b_lto)'
	sha256sum "$oracle" "$pattern" \
		"${module_path%%,*}/drivers/wildcat_drv.so"
} >"$result_dir/versions.txt" 2>&1
dmesg >"$result_dir/dmesg.before.txt"
before_lines=$(wc -l <"$result_dir/dmesg.before.txt")

run_cycle()
{
	name=$1
	config=$2
	cycle=$3
	dir=$result_dir/$name-cycle$cycle

	mkdir -p "$dir"
	sync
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
		echo "$name cycle $cycle: Xorg did not become ready" >&2
		return 1
	fi

	DISPLAY="$display" xrandr --verbose >"$dir/xrandr.before.txt"
	sync
	DISPLAY="$display" taskset -c 0 "$pattern" \
		>"$dir/pattern.txt" 2>"$dir/pattern.stderr"
	grep -q '^PASS:' "$dir/pattern.txt"
	sync
	DISPLAY="$display" taskset -c 0 "$oracle" \
		>"$dir/resize.txt" 2>"$dir/resize.stderr"
	grep -q '^RESULT PASS ' "$dir/resize.txt"
	DISPLAY="$display" xrandr --verbose >"$dir/xrandr.after.txt"
	sync

	kill -TERM "$xorg_pid"
	wait "$xorg_pid"
	xorg_pid=
	test ! -e /tmp/.X1-lock
	test ! -S /tmp/.X11-unix/X1
	grep -q 'Server terminated successfully (0)' "$dir/Xorg.log"
	test "$(grep -c 'RandR framebuffer resized to' "$dir/Xorg.log")" -eq 2
	grep -Eq 'RandR resize: calls=[2-9][0-9]* failures=[01]$' \
		"$dir/Xorg.log"
	! grep -Eq 'Segmentation fault|Fatal server error' \
		"$dir/Xorg.log" "$dir/Xorg.out"
	if fuser /dev/dri/card0 >"$dir/card0.users.txt" 2>&1; then
		echo "$name cycle $cycle: card0 still has users after Xorg exit" >&2
		return 1
	fi
	sync
	echo "$name cycle $cycle: PASS"
}

cycle=1
while test "$cycle" -le 5; do
	run_cycle classic "$source_dir/tests/xorg/xorg.conf.exa-release" "$cycle"
	cycle=$((cycle + 1))
done

cycle=1
while test "$cycle" -le 5; do
	run_cycle driver-pixmaps \
		"$source_dir/tests/xorg/xorg.conf.exa-pixmaps-release" "$cycle"
	cycle=$((cycle + 1))
done

dmesg >"$result_dir/dmesg.after.txt"
tail -n "+$((before_lines + 1))" "$result_dir/dmesg.after.txt" \
	>"$result_dir/dmesg.new.txt"
if grep -Eiq 'BUG:|WARNING:|Oops:|Call Trace:|engine.*(timeout|wedg)|DMA.*timeout' \
	"$result_dir/dmesg.new.txt"; then
	echo "new kernel warning detected" >&2
	exit 1
fi

trap - EXIT HUP INT TERM
sync
echo "RandR resize release gate: PASS"
