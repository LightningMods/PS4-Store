# PS4 build environment for the Store (mirrors .github/workflows/compilation.yml).
# Usage (from the repo root):
#   docker build --platform linux/amd64 -t store-ps4 tools/ps4-build
#   docker run --rm --platform linux/amd64 -v "$PWD":/src store-ps4 make -C /src/store
FROM ubuntu:22.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl wget unzip git make cmake xz-utils python3 \
      clang-12 lld-12 llvm-12 libicu70 && \
    ln -s /usr/bin/clang-12 /usr/bin/clang && ln -s /usr/bin/clang++-12 /usr/bin/clang++ && \
    ln -s /usr/bin/ld.lld-12 /usr/bin/ld.lld && ln -s /usr/bin/llvm-ar-12 /usr/bin/llvm-ar && \
    ln -s /usr/bin/llvm-ranlib-12 /usr/bin/llvm-ranlib && rm -rf /var/lib/apt/lists/*
# PkgTool.Core (.NET) needs OpenSSL 1.1, which 22.04 no longer ships
RUN curl -sLo /tmp/libssl.deb http://archive.ubuntu.com/ubuntu/pool/main/o/openssl/libssl1.1_1.1.1f-1ubuntu2.24_amd64.deb && \
    dpkg -i /tmp/libssl.deb && rm /tmp/libssl.deb
ENV OO_PS4_TOOLCHAIN=/opt/OpenOrbis/PS4Toolchain
WORKDIR /opt
RUN curl -sL https://github.com/LightningMods/OpenOrbis-PS4-Toolchain/releases/download/v0.50001/OOSDK.tar.gz | tar xz -C /opt
RUN git clone --depth 1 https://github.com/bucanero/oosdk_libraries && \
    git clone --depth 1 https://github.com/LightningMods/store-api && \
    git clone --depth 1 https://github.com/bucanero/ps4-libjbc && \
    cp oosdk_libraries/build_rules.mk $OO_PS4_TOOLCHAIN/build_rules.mk
RUN make -C oosdk_libraries/zlib_partial install && \
    make -C oosdk_libraries/polarssl-1.3.9 install && \
    make -C ps4-libjbc install
RUN cd oosdk_libraries/curl-7.64.1 && mkdir orbis && cd orbis && \
    wget -q https://raw.githubusercontent.com/bucanero/SDL-PS4/ps4/cmake/openorbis.cmake && \
    cmake --toolchain openorbis.cmake .. -DCMAKE_USE_POLARSSL=1 -DUSE_UNIX_SOCKETS=0 \
      -DHAVE_GETADDRINFO_THREADSAFE=1 -DENABLE_THREADED_RESOLVER=1 -DENABLE_IPV6=0 && \
    make libcurl && cp lib/libcurl.a $OO_PS4_TOOLCHAIN/lib && cp -R ../include/curl $OO_PS4_TOOLCHAIN/include/
RUN make -C store-api install || echo "store-api install failed (see log)"
WORKDIR /src
