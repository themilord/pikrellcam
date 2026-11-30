# PiKrellCam for Raspberry Pi OS trixie

PiKrellCam is an audio/video recording motion detect program with an OSD web
interface that detects motion using the motion vectors of the Raspberry Pi's
H.264 encoder. It was written by Bill Wilson for the firmware camera stack
(MMAL), which Raspberry Pi OS no longer has since Bookworm.

This fork ports it to **libcamera and the V4L2 encoders of Raspberry Pi OS
trixie** (Debian 13). Motion detection, regions, the OSD, recording, stills,
timelapse, the web page and the scripts work as before. Usage is unchanged and
still documented on the [PiKrellCam webpage](http://billw2.github.io/pikrellcam/pikrellcam.html)
and in the web page's help.

The original MMAL version for Buster and older is
[billw2/pikrellcam](https://github.com/billw2/pikrellcam).

## Requirements

- Raspberry Pi 0 to 4 with a camera libcamera supports (V1, V2, HQ, Camera
  Module 3, ...). The Pi 5 has no H.264 encoder: not supported.
- Raspberry Pi OS trixie (Lite is enough), 32 or 64 bit. Tested on 32 bit.
- `camera_auto_detect=1` in `/boot/firmware/config.txt` (the default) and no
  `start_x`. `rpicam-hello --list-cameras` must show the camera.

## Install

```sh
cd ~
git clone https://github.com/themilord/pikrellcam.git
cd pikrellcam
./install-pikrellcam.sh
```

The script installs the packages, builds pikrellcam (a few minutes on a Pi
Zero), and asks for the web server port, whether to install the motion vector
kernel module (say yes), autostart at boot (a systemd service,
`pikrellcam.service`) and the web password. Then open `http://your_pi:port`.

## The kernel module: why and what

pikrellcam does not compare pictures. For every 16 x 16 block of every frame,
the GPU's H.264 encoder knows where it found that block in the frame before:
these motion vectors are what pikrellcam's motion detection evaluates. MMAL
gave them with `MMAL_PARAMETER_VIDEO_ENCODE_INLINE_VECTORS`. On current Raspberry
Pi OS the encoder is reached through the kernel driver `bcm2835-codec`
(`/dev/video11`), which never switches the vectors on, and nothing else does.

The firmware encoder behind that driver is still the same, so `kernel/` holds a
patched copy of the driver, installed as an out-of-tree DKMS module. Kernel
updates rebuild it, as long as the kernel headers package of your Pi
(`linux-headers-rpi-v6` / `-v7` / `-v7l` / `-v8`) is installed; the install
script installs it.

- A new control "inline motion vectors" (off by default) sets the MMAL
  parameter on the firmware encoder.
- The vector buffer the firmware then sends after each frame is passed on
  marked (`V4L2_BUF_FLAG_TIMECODE`, `"MVEC"` in the timecode user bits), so it
  never ends up in the H.264 stream (`kernel/include/bcm2835-codec-mv.h`).
- Closing the encoder while it encodes waits for every buffer at the VPU. The
  unpatched driver went on early, which gave kernel warnings and an oops in the
  ISP driver when a program was killed while recording. This part is
  `kernel/0001-...patch`, unchanged from the open pull request
  [raspberrypi/linux#7713](https://github.com/raspberrypi/linux/pull/7713) by
  Rabii Rahmouni; the motion vectors are `0002`, on top of it.

Other programs using the encoder are not affected (the control is off for
them). Without the module pikrellcam still runs, records and streams, with
motion detection off (logged at start).

```sh
sudo kernel/install.sh           # build with DKMS, install, reload, check
sudo kernel/install.sh --remove  # back to the kernel's own module
v4l2-ctl -d /dev/video11 -l | grep vectors   # the new control is there
```

The patches are against raspberrypi/linux `rpi-6.18.y` (`kernel/vendor/UPSTREAM`).
A new kernel series with changes in this driver needs the vendored files
updated; once #7713 is merged there, `0001` is dropped.

The motion vectors stay out of tree: Raspberry Pi declined them
([raspberrypi/linux#7809](https://github.com/raspberrypi/linux/issues/7809)),
as marked CAPTURE buffers and a driver control outside mainline do not fit
the V4L2 stateful encoder API, and a separate metadata node does not fit
the M2M framework. So `0002` will not reach the kernel packages; the DKMS
module is the way to get them.

## What changed for the user

| Before (MMAL) | Now |
|---------------|-----|
| legacy camera stack, `start_x=1` | libcamera, `camera_auto_detect=1` (the default) |
| V1, V2, HQ cameras | every camera libcamera supports |
| prebuilt binary in the repository | built on the Pi (`install-pikrellcam.sh`; the Upgrade button rebuilds) |
| MP4Box (gpac) makes the mp4 files | ffmpeg (`-c copy`); Debian 13 has no gpac |
| `/etc/rc.local` autostart | `pikrellcam.service` (systemd) |
| stills at `still_width` x `still_height` | stills at the video size (the next video frame) |
| `image_effect`, `color_effect`, `video_stabilisation`, `raw_capture` | accepted, logged as not available |
| rotation 0 / 90 / 180 / 270 | 0 / 180 (the ISP does not rotate by 90) |
| `exposure_mode` scene presets | normal / short / long exposure profiles of libcamera |
| `annotate_show_motion` | not available (`annotate_show_frame` adds the frame number) |
| Python 2 scripts | Python 3 (from [Noctem's fork](https://github.com/Noctem/pikrellcam)) |

The config files (`~/.pikrellcam`), the motion regions and presets, the web
password and `scripts/` of an older install can be copied over: the settings
keep their names and meanings. `mjpeg_quality` and `still_quality` are still
the firmware's quality numbers (8 and 14 by default); they are converted for
the JPEG encoder, measured to give the same quantization. The sensor mode is
chosen by size and frame rate, as the firmware did; the log lists the modes and
the one used. If you copy `www/.htpasswd` and `www/config-user.php`, run the
install script again: nginx and PHP (user www-data) must be able to read them.

## How the frames go

```
libcamera (ISP) --> main stream, video size --> annotate text --> H.264 encoder /dev/video11
                |                                    --> circular buffer, recordings (ffmpeg -> mp4)
                |                                    --> motion vectors --> motion.c
                |                --> on a still request --> JPEG encoder /dev/video31 --> still
                --> lores stream, mjpeg size --> OSD --> JPEG encoder /dev/video31 --> mjpeg.jpg
```

The firmware used to draw the annotate text and do the preview resize and both
JPEG encodes. Now the ISP makes the preview size, the GPU's JPEG encoder
(`/dev/video31`) makes the JPEGs (libjpeg-turbo when it is not there), and the
CPU draws the text.

## Measured on a Pi Zero W

OV5647 (V1) camera, Raspberry Pi OS trixie 32 bit, kernel 6.18.60, video
1640x1232 at 24 fps (from the 1296x972 binned sensor mode), 800x592 preview at
6 fps:

- pikrellcam uses 34 % of the Zero's one core (63 % with the JPEGs done by
  libjpeg on the CPU); the system is about 60 % idle.
- The vectors are in pixels and point back (a block that moved by +4, +2 gives
  -4, -2), one buffer per frame, none for key frames.
- Motion events record with pre and post capture; start, stop and kill leave
  the kernel log clean.

Board tests, run on the Pi (`make -C tools/mvtest`, with `pikrellcam.service`
stopped):

| Test | What |
|------|------|
| `sudo tools/mvtest/mvtest` | the encoder with made-up frames: vectors off / on, closing while encoding |
| `sudo tools/mvtest/jpegtest` | the JPEG encoder against libjpeg: sizes, error per plane, open / close |
| `tools/mvtest/startstop.sh 10` | pikrellcam started and stopped, recording every other run; every recording must become an mp4 |
| `tools/mvtest/killtest.sh` | pikrellcam killed while streaming, kernel log checked |

All passed on the Zero W with the module from `0001` + `0002` (2026-11-30):
`mvtest -c 20`, `jpegtest`, `killtest.sh` 3 times, `startstop.sh 6`.

## Not done / limits

- Stills at their own resolution (`still_width`): they are the video frame.
- Bookworm (kernel 6.12, older libcamera): not built or tried.
- The motion thresholds were tuned for the MMAL vectors, which these are; so
  far tested with a camera pan, not yet with a person walking through.
- JPEGs are written from the camera's YUV as it is (Rec. 709, limited range
  from 1280 pixels wide), as libjpeg did before: slightly flat contrast.

## License

PiKrellCam: GPL-3.0 (`LICENSE`), Bill Wilson and contributors. The driver in
`kernel/` is from the Linux kernel (Raspberry Pi), GPL-2.0, as is the patch.
