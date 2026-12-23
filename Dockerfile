ARG ARCH=aarch64
# Base image from Dockerfile.openvpn3 (OpenVPN3 tree, asio, static deps, toolchain).
# Declared before any FROM so the builder-stage FROM can resolve it.
ARG OVPN3_BASE=openvpn3-base-$ARCH

# ── Go build stage: the userspace netstack + proxy sidecar ─────────────────
FROM docker.io/golang:1.27.5 AS gobuilder
ARG ARCH
ENV CGO_ENABLED=0
COPY ./app/netstack /src/netstack
COPY ci/go-notices.sh /src/go-notices.sh
WORKDIR /src/netstack
RUN case "$ARCH" in \
        aarch64) export GOARCH=arm64 ;; \
        armv7hf) export GOARCH=arm GOARM=7 ;; \
    esac && \
    go build -ldflags='-s -w' -o /netstack_proxy . && \
    ls -l /netstack_proxy && \
    sh /src/go-notices.sh 'lib/netstack_proxy, the Go netstack sidecar' . > /netstack_licenses.txt

# hadolint ignore=DL3006
FROM $OVPN3_BASE AS builder
ARG ARCH

# ── build the OpenVPN3 client (tun_probe) ──────────────────────────────────
# Copy only the probe source first so this slow compile stays cached. The core
# can't be a standalone lib, so tun_probe is added as a target in the openvpn3
# tree; USE_TUN_BUILDER routes packets to our TunBuilderBase callbacks.
COPY ./app/probe /opt/app/probe
# isoc23_compat.c satisfies __isoc23_* @ GLIBC_2.38 references so tun_probe
# still loads below OS 12.10.
RUN cp /opt/app/probe/tun_probe.cpp /src/openvpn3/test/ovpncli/tun_probe.cpp && \
    cp /opt/app/probe/isoc23_compat.c /src/openvpn3/test/ovpncli/isoc23_compat.c && \
    { \
      echo ''; \
      echo 'add_executable(tun_probe tun_probe.cpp isoc23_compat.c)'; \
      echo 'target_compile_definitions(tun_probe PRIVATE USE_TUN_BUILDER)'; \
      echo 'target_compile_options(tun_probe PRIVATE -O1)'; \
      echo 'add_core_dependencies(tun_probe)'; \
      echo 'target_link_libraries(tun_probe xkey pthread dl)'; \
    } >> /src/openvpn3/test/ovpncli/CMakeLists.txt

ARG MAKE_JOBS=1
# Point pkg-config at the static OpenSSL; an empty PKG_CONFIG_SYSROOT_DIR keeps
# the .pc's absolute /opt/ovpn3-deps paths from being re-prefixed with the sysroot.
RUN . /opt/axis/acapsdk/environment-setup* && \
    cd /src/openvpn3 && \
    PKG_CONFIG_PATH=/opt/ovpn3-deps/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR= \
    cmake -B build \
        -DCMAKE_TOOLCHAIN_FILE=/opt/ovpn3/toolchain.cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=OFF \
        -DASIO_INCLUDE_DIR=/src/deps/asio/asio/include \
        -DLZ4_INCLUDE_DIR=/opt/ovpn3-deps/include \
        -DLZ4_LIBRARY=/opt/ovpn3-deps/lib/liblz4.a && \
    cmake --build build -j"$MAKE_JOBS" --target tun_probe && \
    mkdir -p /opt/app/lib && \
    cp "$(find /src/openvpn3/build -name tun_probe -type f | head -n1)" /opt/app/lib/tun_probe && \
    ${STRIP:-strip} /opt/app/lib/tun_probe || true; \
    ls -l /opt/app/lib/tun_probe

# ── build + package the ACAP ───────────────────────────────────────────────
COPY ./app /opt/app/
COPY --from=gobuilder /netstack_proxy /opt/app/lib/netstack_proxy
COPY --from=gobuilder /netstack_licenses.txt /tmp/netstack_licenses.txt
WORKDIR /opt/app
# The camera shows only the package's LICENSE: the app's AGPL (app/LICENSE),
# then each bundled component's exact source and license, read from the
# sources that were built.
RUN rule() { printf '\n==============================================================================\n%s\n==============================================================================\n\n' "$1"; } && \
    { cat LICENSE; \
      printf '\n\n==== Third-party software in this package ====\n'; \
      printf '\nBuild steps and this app'"'"'s source: https://github.com/Mo3he/Axis_Cam_OpenVPN\n'; \
      for c in 'OpenVPN3 core, in lib/tun_probe:/src/openvpn3:https://github.com/OpenVPN/openvpn3' \
               'asio, in lib/tun_probe:/src/deps/asio/asio:https://github.com/chriskohlhoff/asio' \
               'LZ4, in lib/tun_probe:/src/deps/lz4/lib:https://github.com/lz4/lz4' \
               'OpenSSL, in lib/tun_probe:/src/deps/openssl:https://github.com/openssl/openssl'; do \
          name=${c%%:/*}; rest=${c#*:}; dir=${rest%%:*}; url=${rest#*:}; \
          commit=$(git -C "$dir" rev-parse HEAD 2>/dev/null || git -C "${dir%/*}" rev-parse HEAD); \
          rule "$name"; printf 'Source: %s/tree/%s\n\n' "$url" "$commit"; \
          files=$(find "$dir" -maxdepth 1 -type f \( -iname 'LICENSE*' -o -iname 'COPYING*' -o -iname 'COPYRIGHT*' -o -iname 'NOTICE*' \) | sort); \
          [ -n "$files" ] || { echo "no license file in $dir" >&2; exit 1; }; \
          for f in $files; do cat "$f"; printf '\n'; done; \
      done; \
      rule 'Go netstack sidecar'; cat /tmp/netstack_licenses.txt; } > LICENSE.full && \
    mv LICENSE.full LICENSE
# AXIS OS sends no caching rules with the .js and .css files, so after an update a
# browser could go on using those of the version before. The pages therefore ask
# for them with a fingerprint of the page files behind the name.
RUN v=$(find /opt/app/html -type f | LC_ALL=C sort | xargs cat | md5sum | cut -c1-8) && \
    find /opt/app/html -name '*.html' -exec sed -i -E "s/((href|src)=\"[^\":?#]+\.(js|css))\"/\1?v=$v\"/g" {} + && \
    grep -rqF "?v=$v" /opt/app/html

RUN chmod 755 lib/netstack_proxy && \
    sed -i "s/\"BUILDARCH\"/\"$ARCH\"/" manifest.json && \
    . /opt/axis/acapsdk/environment-setup* && acap-build .

FROM scratch
COPY --from=builder /opt/app/*eap /
