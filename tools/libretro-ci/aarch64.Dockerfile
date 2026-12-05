# The toolchain of libretro's libretro-build-aarch64-ubuntu:latest image, which builds Brimir's Linux arm64 core on the
# buildbot: the Dockerfile in https://git.libretro.com/libretro-infrastructure/libretro-build-aarch64-ubuntu (Ubuntu
# 24.04, GCC 14 and 16 from ppa:ubuntu-toolchain-r/test, CMake from Kitware's repository). The copy on Docker Hub
# (reallibretroretroarch/libretro-build-aarch64-ubuntu) is older (CMake 3.25, no GCC 14); this one keeps the current
# image's base, compilers and CMake and leaves out the packages Brimir's build does not use. Build it on an arm64 host.
FROM ubuntu:noble

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y \
        build-essential \
        ca-certificates \
        git \
        gnupg \
        gpg \
        make \
        ninja-build \
        software-properties-common \
        wget \
    && rm -rf /var/lib/apt/lists/*

RUN apt-key adv --keyserver keyserver.ubuntu.com --recv-keys 2C277A0A352154E5 1E9377A2BA9EF27F \
    && add-apt-repository "deb https://ppa.launchpadcontent.net/ubuntu-toolchain-r/test/ubuntu noble main" \
    && apt-get update \
    && apt-get install -y gcc-14 g++-14 gcc-16 g++-16 \
    && update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-14 200 \
    && update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-14 200 \
    && update-alternatives --install /usr/bin/gcc gcc /usr/bin/gcc-16 100 \
    && update-alternatives --install /usr/bin/g++ g++ /usr/bin/g++-16 100 \
    && rm -rf /var/lib/apt/lists/*

RUN wget -O - https://apt.kitware.com/keys/kitware-archive-latest.asc | gpg --dearmor -o /usr/share/keyrings/kitware-archive-keyring.gpg \
    && echo 'deb [signed-by=/usr/share/keyrings/kitware-archive-keyring.gpg] https://apt.kitware.com/ubuntu/ noble main' > /etc/apt/sources.list.d/kitware.list \
    && apt-get update \
    && apt-get install -y cmake \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
CMD ["/bin/bash"]
