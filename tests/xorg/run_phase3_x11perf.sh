#!/bin/sh
set -eu

output_dir=${1:-/root/wildcat/ddx-phase3/x11perf}
requested_control=${2:-all}
source_dir=/root/wildcat/xorg-video-wildcat
build_dir=$source_dir/build-release
config_dir=$source_dir/tests/xorg
release_modules=/root/wildcat/ddx-release/lib64/xorg/modules,/usr/lib64/xorg/modules
system_modules=/usr/lib64/xorg/modules
display=:1

mkdir -p "$output_dir"
if pgrep -x Xorg >/dev/null; then
	echo "an Xorg process is already running; refusing to disturb it" >&2
	pgrep -a Xorg >&2
	exit 2
fi
if test -e /tmp/.X1-lock || test -S /tmp/.X11-unix/X1; then
	echo "display :1 has a stale-looking lock or socket" >&2
	exit 2
fi

{
	date -Ins
	uname -a
	pkg-config --modversion xorg-server libdrm pixman-1
	x11perf -version 2>&1 | sed -n '1p'
	file /usr/bin/Xorg /usr/bin/x11perf "$build_dir/tests/wildcat-pattern-compare" \
		/root/wildcat/ddx-release/lib64/xorg/modules/drivers/wildcat_drv.so
	meson configure "$build_dir" | \
		grep -E '^(  buildtype|  optimization|  debug )'
	sha256sum "$build_dir/tests/wildcat-pattern-compare" \
		/root/wildcat/ddx-release/lib64/xorg/modules/drivers/wildcat_drv.so
} >"$output_dir/versions.txt" 2>&1

run_control()
{
	name=$1
	config=$2
	module_path=$3
	dir=$output_dir/$name

	mkdir -p "$dir"
	# The Blade may need a hard reset after a kernel failure.  Start with no
	# unrelated filesystem writes pending and preserve completed results.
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
		echo "START_FAILED" >"$dir/status.txt"
		kill -TERM "$xorg_pid" 2>/dev/null || true
		wait "$xorg_pid" 2>/dev/null || true
		sync
		dmesg >"$dir/dmesg.after.txt"
		diff -u "$dir/dmesg.before.txt" "$dir/dmesg.after.txt" \
			>"$dir/dmesg.diff.txt" || true
		return 0
	fi

	DISPLAY="$display" xdpyinfo >"$dir/xdpyinfo.txt"
	DISPLAY="$display" xrandr --verbose >"$dir/xrandr.txt"
	sync
	env DISPLAY="$display" taskset -c 0 \
		"$build_dir/tests/wildcat-pattern-compare" \
		>"$dir/pattern.txt" 2>"$dir/pattern.stderr"
	sync
	: >"$dir/x11perf.raw.txt"
	: >"$dir/x11perf.stderr"
	: >"$dir/completed-selectors.txt"
	echo "RUNNING" >"$dir/status.txt"
	sync
	failed_selector=
	for selector in \
		rect10 rect100 rect500 \
		copywinwin10 copywinwin100 copywinwin500 \
		putimage10 putimage100 putimage500 \
		shmput10 shmput100 shmput500 \
		comppixwin10 comppixwin100 comppixwin500
	do
		echo "$selector" >"$dir/active-selector.txt"
		sync
		if env DISPLAY="$display" taskset -c 0 \
		   x11perf -repeat 7 -time 1 "-$selector" \
		   >>"$dir/x11perf.raw.txt" 2>>"$dir/x11perf.stderr"; then
			echo "$selector" >>"$dir/completed-selectors.txt"
			sync
		else
			failed_selector=$selector
			break
		fi
	done

	echo "XORG_TEARDOWN" >"$dir/active-selector.txt"
	# Teardown triggered the prior panic.  Persist every completed selector
	# before asking Xorg to drop DRM master and close the device.
	sync
	kill -TERM "$xorg_pid"
	wait "$xorg_pid" 2>/dev/null || true
	sync
	dmesg >"$dir/dmesg.after.txt"
	diff -u "$dir/dmesg.before.txt" "$dir/dmesg.after.txt" \
		>"$dir/dmesg.diff.txt" || true
	fuser /dev/dri/card0 >"$dir/card0.users.txt" 2>&1 || true
	if test -n "$failed_selector"; then
		echo "FAIL $failed_selector" >"$dir/status.txt"
	else
		echo "PASS" >"$dir/status.txt"
	fi
	echo "DONE" >"$dir/active-selector.txt"
	sync
	sleep 1
	test -z "$failed_selector"
}

run_requested_control()
{
	name=$1
	config=$2
	module_path=$3

	if test "$requested_control" = all || test "$requested_control" = "$name"; then
		run_control "$name" "$config" "$module_path"
	fi
}

case "$requested_control" in
all|modesetting-default|modesetting-none|modesetting-shadow|wildcat-noaccel-release)
	;;
*)
	echo "unknown control: $requested_control" >&2
	exit 2
	;;
esac

run_requested_control modesetting-default \
	"$config_dir/xorg.conf.modesetting-default" "$system_modules"
run_requested_control modesetting-none \
	"$config_dir/xorg.conf.modesetting-none" "$system_modules"
run_requested_control modesetting-shadow \
	"$config_dir/xorg.conf.modesetting-shadow" "$system_modules"
run_requested_control wildcat-noaccel-release \
	"$config_dir/xorg.conf.noaccel-release" "$release_modules"
