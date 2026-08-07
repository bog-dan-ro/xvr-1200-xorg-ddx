#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

name=${1:?control name required}
config=${2:?Xorg config required}
output_dir=${3:?output directory required}
perf_mode=${PERF_MODE:-stat}
source_dir=/root/wildcat/xf86-video-wildcat
build_dir=$source_dir/build-phase4-release
module_path=/root/wildcat/ddx-phase4-release/lib64/xorg/modules,/usr/lib64/xorg/modules
workload=$build_dir/tests/wildcat-qt6-complex-workload
kernel_module=${WC_KERNEL_MODULE:-/root/wildcat/6.12.101/wildcat_kms-phase4.ko}
display=:1
xorg_pid=

if test -e "$output_dir"; then
	echo "result directory already exists: $output_dir" >&2
	exit 2
fi
if pgrep -x Xorg >/dev/null || test -e /tmp/.X1-lock || \
   test -S /tmp/.X11-unix/X1; then
	echo "Xorg or display :1 state is already active" >&2
	exit 2
fi
mkdir -p "$output_dir"
case "$perf_mode" in
stat|record)
	;;
*)
	echo "unknown PERF_MODE: $perf_mode" >&2
	exit 2
	;;
esac

cleanup()
{
	if test -n "$xorg_pid"; then
		kill -TERM "$xorg_pid" 2>/dev/null || true
		wait "$xorg_pid" 2>/dev/null || true
	fi
	sync
}
trap cleanup EXIT HUP INT TERM

sync
dmesg >"$output_dir/dmesg.before.txt"
taskset -c 0 Xorg "$display" -ac -noreset -nolisten tcp \
	-config "$config" -modulepath "$module_path" \
	-logfile "$output_dir/Xorg.log" -keeptty vt8 \
	>"$output_dir/Xorg.out" 2>&1 &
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
	exit 1
fi

sync
if test "$perf_mode" = stat; then
	perf stat -C 0 -o "$output_dir/perf-stat.txt" \
		-e task-clock,context-switches,page-faults,cycles,instructions,cache-references,cache-misses \
		-- env DISPLAY="$display" QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
		QT_AUTO_SCREEN_SCALE_FACTOR=0 taskset -c 0 "$workload" \
		--scene resize --steps 24 --samples 3 --interval-ms 1 \
		--startup-ms 150 --settle-ms 25 \
		>"$output_dir/workload.txt" 2>"$output_dir/workload.stderr"
	grep -q '^RESULT PASS scene=resize samples=3 ' "$output_dir/workload.txt"
else
	perf record -C 0 -F 99 -o "$output_dir/perf.data" \
		-- env DISPLAY="$display" QT_QPA_PLATFORM=xcb QT_SCALE_FACTOR=1 \
		QT_AUTO_SCREEN_SCALE_FACTOR=0 taskset -c 0 "$workload" \
		--scene resize --steps 24 --samples 1 --interval-ms 1 \
		--startup-ms 150 --settle-ms 25 \
		>"$output_dir/workload.txt" 2>"$output_dir/workload.stderr"
	grep -q '^RESULT PASS scene=resize samples=1 ' "$output_dir/workload.txt"
	perf report -i "$output_dir/perf.data" --stdio --no-children \
		--sort comm,dso,symbol --percent-limit 0.25 \
		>"$output_dir/perf-report.txt" 2>"$output_dir/perf-report.stderr"
fi
sync

kill -TERM "$xorg_pid"
wait "$xorg_pid"
xorg_pid=
grep -q 'Server terminated successfully (0)' "$output_dir/Xorg.log"
grep -q 'failures=0' "$output_dir/Xorg.log"
dmesg >"$output_dir/dmesg.after.txt"
diff -u "$output_dir/dmesg.before.txt" "$output_dir/dmesg.after.txt" \
	>"$output_dir/dmesg.diff.txt" || true
if grep -Eiq 'BUG:|WARNING:|Oops:|Call Trace:|engine.*(timeout|wedg)|DMA.*timeout' \
	"$output_dir/dmesg.diff.txt"; then
	echo "$name: new kernel warning detected" >&2
	exit 1
fi
if fuser /dev/dri/card0 >"$output_dir/card0.users.txt" 2>&1; then
	echo "$name: card0 still has users after Xorg exit" >&2
	exit 1
fi

{
	echo "control=$name"
	uname -a
	perf --version
	meson configure "$build_dir" | \
		grep -E '^(  buildtype|  optimization|  debug |  b_ndebug)'
	sha256sum "$workload" \
		/root/wildcat/ddx-phase4-release/lib64/xorg/modules/drivers/wildcat_drv.so \
		"$kernel_module"
} >"$output_dir/versions.txt" 2>&1
echo PASS >"$output_dir/status.txt"
trap - EXIT HUP INT TERM
sync
echo "$name perf resize: PASS"
