#!/bin/sh
# Board test: kills pikrellcam with SIGKILL while it streams (camera dmabufs
# imported into the encoder, motion vectors on) and looks at what the kernel
# says while the dying process's devices are released.
#
# With the unpatched flush in bcm2835-codec the encoder was released with
# buffers still at the VPU: videobuf2 warned (WARNING ... __vb2_queue_cancel,
# then op_buffer_cb on cancelled buffers), Pi Zero W, 2026-11-29. The fixed
# driver waits for them: no encoder warning. A NULL pointer oops in the ISP
# driver (bcm2835_isp_buffer_cleanup) can still follow a SIGKILL: that is in
# Raspberry Pi's ISP driver, not in our patch, and needs a reboot. pikrellcam
# itself stops the camera before it exits, so only kills reach it.
#
# Usage (on the Pi, pikrellcam.service stopped): tools/mvtest/killtest.sh
# Exit 0: no encoder warning. Reboot afterwards if it says so.
set -u
PKC=$HOME/pikrellcam
sudo dmesg -C
setsid "$PKC/pikrellcam" >/dev/null 2>&1 < /dev/null &
sleep 20
P=$(pgrep -x pikrellcam)
[ -n "$P" ] || { echo "pikrellcam did not start"; exit 2; }
kill -KILL $P
sleep 8
LOG=$(sudo dmesg)
codec=$(echo "$LOG" | grep -c -E 'WARNING.*(__vb2_queue_cancel|op_buffer_cb|ip_buffer_cb)|bcm2835_codec_flush_buffers: Timeout')
isp=$(echo "$LOG" | grep -c -E 'bcm2835_isp_buffer_cleanup|Unable to handle kernel')
left=$(pgrep -x pikrellcam | wc -l)
echo "encoder warnings: $codec, ISP oops lines: $isp, pikrellcam processes left: $left"
[ "$isp" -gt 0 ] || [ "$left" -gt 0 ] && echo "the kernel needs a reboot"
[ "$codec" -eq 0 ] && { echo PASS; exit 0; }
echo FAIL
exit 1
