#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

display=:1
display_number=1
xorg_binary=${WC_XORG_BINARY:-Xorg}
config=${WC_GATE1_CONFIG:-/root/wildcat/xf86-video-wildcat/tests/xorg/xorg.conf.noaccel}
modulepath=${WC_GATE1_MODULEPATH:-/root/wildcat/ddx-install/lib64/xorg/modules,/usr/lib64/xorg/modules}
probe=${WC_GATE1_PROBE:-/root/wildcat/xf86-video-wildcat/build/tests/wildcat-pattern-compare}
extra_probe=${WC_GATE1_EXTRA_PROBE:-}
result_dir=${WC_GATE1_RESULT_DIR:-/root/wildcat/ddx-gate1}

mkdir -p "$result_dir"
if pgrep -x Xorg >/dev/null; then
	echo "an Xorg process is already running; refusing to disturb it" >&2
	pgrep -a Xorg >&2
	exit 2
fi
sync
dmesg >"$result_dir/dmesg.before.txt"
before_lines=$(wc -l <"$result_dir/dmesg.before.txt")

cycle=1
while test "$cycle" -le 5; do
	log="$result_dir/Xorg.cycle${cycle}.log"
	out="$result_dir/Xorg.cycle${cycle}.out"

	sync
	rm -f "/tmp/.X${display_number}-lock" "/tmp/.X11-unix/X${display_number}"
	"$xorg_binary" "$display" -config "$config" -modulepath "$modulepath" \
		-logfile "$log" -ac -nolisten tcp -noreset vt8 >"$out" 2>&1 &
	xpid=$!
	ready=0
	attempt=1
	while test "$attempt" -le 15; do
		if DISPLAY="$display" xdpyinfo >/dev/null 2>&1; then
			ready=1
			break
		fi
		if ! kill -0 "$xpid" 2>/dev/null; then
			break
		fi
		sleep 1
		attempt=$((attempt + 1))
	done
	if test "$ready" -ne 1; then
		kill -TERM "$xpid" 2>/dev/null || true
		wait "$xpid" 2>/dev/null || true
		echo "cycle $cycle: Xorg did not become ready" >&2
		exit 1
	fi

	DISPLAY="$display" "$probe" >"$result_dir/pattern.cycle${cycle}.txt" 2>&1
	if test -n "$extra_probe"; then
		DISPLAY="$display" "$extra_probe" \
			>"$result_dir/extra-probe.cycle${cycle}.txt" 2>&1
	fi
	DISPLAY="$display" xrandr --query >"$result_dir/xrandr.cycle${cycle}.txt" 2>&1
	if test "$cycle" -eq 1; then
		DISPLAY="$display" xdpyinfo >"$result_dir/xdpyinfo.txt" 2>&1
		DISPLAY="$display" xdpyinfo -queryExtensions \
			>"$result_dir/xdpyinfo.extensions.txt" 2>&1
		DISPLAY="$display" xdpyinfo -ext MIT-SHM \
			>"$result_dir/xdpyinfo.mitshm.txt" 2>&1
		DISPLAY="$display" xvinfo >"$result_dir/xvinfo.txt" 2>&1
	fi

	kill -TERM "$xpid"
	if ! wait "$xpid"; then
		echo "cycle $cycle: Xorg did not exit successfully" >&2
		exit 1
	fi
	test ! -e "/tmp/.X${display_number}-lock"
	test ! -e "/tmp/.X11-unix/X${display_number}"
	grep -q 'Server terminated successfully (0)' "$log"
	grep -q 'failures=0' "$log"
	sync
	echo "cycle $cycle: PASS"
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

sync
echo "Gate 1 five-cycle stability loop: PASS"
