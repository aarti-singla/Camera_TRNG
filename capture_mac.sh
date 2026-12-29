#!/bin/sh
# Capture raw grayscale frames from the Mac's built-in camera.
# Usage: ./capture_mac.sh [frames] [width] [height] > frames.raw
# First time: brew install ffmpeg, and allow camera access for Terminal.
# List cameras with: ffmpeg -f avfoundation -list_devices true -i ""
FRAMES=${1:-60}
W=${2:-640}
H=${3:-480}
SKIP=30 # dropped from the start while exposure settles
# passthrough: do not duplicate frames to hold a constant rate
ffmpeg -nostdin -hide_banner -loglevel error \
  -f avfoundation -framerate 30 -video_size "${W}x${H}" -i "0" \
  -fps_mode passthrough -frames:v "$((FRAMES + SKIP))" -pix_fmt gray -f rawvideo - \
  | tail -c "+$((SKIP * W * H + 1))"
