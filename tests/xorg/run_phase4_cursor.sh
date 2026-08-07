#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

output_dir=${1:-/root/wildcat/ddx-phase4-results/cursor-release}
requested_control=${2:-all}
xorg_binary=${WC_XORG_BINARY:-Xorg}
source_dir=${WC_SOURCE_DIR:-/root/wildcat/xf86-video-wildcat}
build_dir=${WC_BUILD_DIR:-$source_dir/build-phase4-release}
config_dir=${WC_CONFIG_DIR:-$source_dir/tests/xorg}
module_path=${WC_MODULE_PATH:-/root/wildcat/ddx-phase4-release/lib64/xorg/modules,/usr/lib64/xorg/modules}
oracle=${WC_CURSOR_ORACLE:-$build_dir/tests/wildcat-cursor-oracle}
pattern=${WC_PATTERN_PROBE:-$build_dir/tests/wildcat-pattern-compare}
driver_module=${WC_DDX_MODULE:-/root/wildcat/ddx-phase4-release/lib64/xorg/modules/drivers/wildcat_drv.so}
kernel_module=${WC_KERNEL_MODULE:-/root/wildcat/6.12.101-fastconv/wildcat_kms-phase4-fastconv.ko}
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
case "$requested_control" in
all|software|hardware)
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
	pkg-config --modversion xorg-server libdrm x11 xcursor
	file "$xorg_binary" "$oracle" "$pattern" "$driver_module" \
		"$kernel_module"
	meson configure "$build_dir" | \
		grep -E '^(  buildtype|  optimization|  debug |  b_ndebug|  b_lto)'
	sha256sum "$oracle" "$pattern" "$driver_module" "$kernel_module"
} >"$output_dir/versions.txt" 2>&1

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
	sync
	set -- $(awk '{ print $14, $15 }' "/proc/$xorg_pid/stat")
	before_user=$1
	before_system=$2
	DISPLAY="$display" taskset -c 0 "$oracle" \
		>"$dir/cursor-oracle.txt" 2>"$dir/cursor-oracle.time.txt"
	grep -q '^RESULT PASS ' "$dir/cursor-oracle.txt"
	set -- $(awk '{ print $14, $15 }' "/proc/$xorg_pid/stat")
	after_user=$1
	after_system=$2
	{
		echo "xorg_user_ticks=$((after_user - before_user))"
		echo "xorg_system_ticks=$((after_system - before_system))"
	} >"$dir/xorg-cpu.txt"
	sync

	kill -TERM "$xorg_pid"
	wait "$xorg_pid"
	xorg_pid=
	test ! -e /tmp/.X1-lock
	test ! -S /tmp/.X11-unix/X1
	grep -q 'Server terminated successfully (0)' "$dir/Xorg.log"
	grep -q 'Hardware cursor: .* failures=0' "$dir/Xorg.log"
	if test "$name" = hardware; then
		grep -q '^CAP requested=64x64 best=32x32$' \
			"$dir/cursor-oracle.txt"
		grep -Eq 'Hardware cursor: load=[1-9][0-9]* .* move=[1-9][0-9]* failures=0' \
			"$dir/Xorg.log"
		grep -q 'hardware cursor enabled' "$dir/Xorg.log"
	else
		grep -q 'Hardware cursor: load=0 show=0 hide=0 move=0 failures=0' \
			"$dir/Xorg.log"
		grep -q 'software cursor enabled' "$dir/Xorg.log"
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

if test "$requested_control" = all || test "$requested_control" = software; then
	run_control software "$config_dir/xorg.conf.exa-release"
fi
if test "$requested_control" = all || test "$requested_control" = hardware; then
	run_control hardware "$config_dir/xorg.conf.exa-cursor-release"
fi

trap - EXIT HUP INT TERM
sync
echo "Phase 4 cursor release comparison: PASS"
