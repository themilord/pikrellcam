#!/bin/sh
# Board test: starts and stops pikrellcam N times (each run encodes with motion
# vectors on; every other run records a few seconds) and checks after each stop
# that pikrellcam is gone within 10 s and that the kernel log has no warning or
# oops from the encoder driver.
#
# Every recording must end up as an mp4: quitting two seconds after a record
# stop deleted the .h264 before the background ffmpeg had opened it.
#
# Before the fixes this showed: pikrellcam hanging after SIGTERM (signal handler
# deadlock, a forked child running exit()), and bcm2835-codec letting the release
# go on with buffers still at the VPU -> videobuf2 warnings and a kernel oops
# ("Unable to handle kernel NULL pointer dereference", Pi Zero W, 2026-11-29).
#
# Usage (on the Pi, as pi with sudo, pikrellcam.service stopped):
#   tools/mvtest/startstop.sh [rounds]        default 10
# Exit 0: all rounds clean.
set -u
N=${1:-10}
PKC=$HOME/pikrellcam
FIFO=$PKC/www/FIFO
fail=0

problems() {
	sudo dmesg | grep -E 'WARNING:|Oops|Unable to handle|Timeout waiting for buffers|BUG:' | head -3
}

sudo dmesg -C
videos=$(ls "$PKC"/media/videos/*.mp4 2>/dev/null | wc -l)
for i in $(seq 1 "$N"); do
	"$PKC/pikrellcam" >/dev/null 2>&1 &
	P=$!
	sleep 15
	if [ $((i % 2)) -eq 0 ] && kill -0 $P 2>/dev/null; then
		# a FIFO write blocks without a reader: only while pikrellcam runs, with a time limit
		timeout 5 sh -c "echo 'record on' > $FIFO"; sleep 4
		timeout 5 sh -c "echo 'record off' > $FIFO"; sleep 2
	fi
	kill -TERM $P 2>/dev/null
	t=0
	while kill -0 $P 2>/dev/null && [ $t -lt 10 ]; do sleep 1; t=$((t + 1)); done
	k=$(problems)
	if [ -n "$k" ]; then
		echo "round $i: kernel log:"; echo "$k" | sed 's/^/    /'
		echo "FAIL (the kernel may need a reboot)"
		exit 1
	fi
	if kill -0 $P 2>/dev/null; then
		# not waited for: a process the kernel cannot finish would hang us
		echo "round $i: pikrellcam still running 10 s after SIGTERM"
		kill -KILL $P 2>/dev/null
		echo FAIL
		exit 1
	fi
	wait $P 2>/dev/null
	left=$(pgrep -x pikrellcam | wc -l)
	if [ $((i % 2)) -eq 0 ]; then
		# the conversion runs in the background: wait for its mp4 (ffmpeg is slow to start)
		t2=0
		while [ "$(ls "$PKC"/media/videos/*.mp4 2>/dev/null | wc -l)" -le "$videos" ] && [ $t2 -lt 60 ]; do
			sleep 2; t2=$((t2 + 2))
		done
		now=$(ls "$PKC"/media/videos/*.mp4 2>/dev/null | wc -l)
		if [ "$now" -le "$videos" ]; then
			echo "round $i: the recording did not become an mp4"
			fail=1
		fi
		videos=$now
	fi
	echo "round $i: stopped after ${t} s, $left pikrellcam processes left, kernel log clean"
	[ "$left" -eq 0 ] || fail=1
done
[ $fail -eq 0 ] && echo PASS || echo FAIL
exit $fail
