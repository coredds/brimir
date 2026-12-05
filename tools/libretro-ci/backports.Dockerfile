# The toolchain of libretro's libretro-build-amd64-ubuntu:backports image, which builds Brimir's Linux x64 core on the
# buildbot: Dockerfile.backports in https://git.libretro.com/libretro-infrastructure/libretro-build-amd64-ubuntu (Ubuntu
# 18.04, CMake from ppa:savoury1/build-tools, GCC 14 from ppa:ubuntu-toolchain-r/test). That image is not on Docker
# Hub; this one keeps its base, PPAs, CMake and compilers and leaves out the packages Brimir's build does not use.
FROM ubuntu:bionic

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y \
        build-essential \
        ca-certificates \
        curl \
        git \
        make \
        ninja-build \
        software-properties-common \
        xz-utils \
    && rm -rf /var/lib/apt/lists/*

RUN add-apt-repository -y ppa:savoury1/build-tools \
    && add-apt-repository -y ppa:savoury1/gcc-defaults-12 \
    && add-apt-repository -y ppa:ubuntu-toolchain-r/test \
    && apt-get update -y \
    && apt-get install -y cmake gcc-14 g++-14 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
CMD ["/bin/bash"]
