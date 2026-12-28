# The image of "nfcxx container" (scripts/nfcxx-container.rb): what "nfcxx nix" needs to build tools/nix, and the pieces
# for --x11 and --wayland with a small program to try each.
FROM ubuntu:24.04
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      ruby ninja-build cmake g++ curl unzip ca-certificates liblzma-dev git \
      xauth x11-apps \
      waypipe foot fonts-dejavu-core \
 && rm -rf /var/lib/apt/lists/* \
 && git config --system safe.directory '*'
