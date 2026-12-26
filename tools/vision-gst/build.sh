#!/bin/sh
# Builds the GStreamer element visionfilter: build.sh DIR/libgstvisionfilter.so. Needs GStreamer's headers
# (apt: libgstreamer-plugins-base1.0-dev). GST_PLUGIN_PATH=DIR lets GStreamer find it.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
pkg="gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0"
# shellcheck disable=SC2046
exec "${CC:-cc}" -std=gnu11 -O2 -shared -fPIC -Wall -Wextra -Wno-unused-parameter $(pkg-config --cflags $pkg) \
  -o "${1:?usage: build.sh DIR/libgstvisionfilter.so}" "$here/visionfilter.c" $(pkg-config --libs $pkg) -ldl
