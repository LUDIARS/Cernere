# syntax=docker/dockerfile:1
# Cernere の C++ 版 (cernere-server / cernere-migrate / cernere-admin) のコンテナ。リポジトリの最上位で作る:
#   docker build -f native/Dockerfile -t cernere-native .
# 依存は CMakeLists.txt の固定 (コミット / SHA256) どおりに取る。動かし方は deploy/CUTOVER.md。
FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential ca-certificates cmake git ninja-build libssl-dev libpq-dev libcrypt-dev \
    && rm -rf /var/lib/apt/lists/*
# 依存の書庫に ASCII 以外の名前がある。C ロケールのままだと CMake が展開できない。
ENV LANG=C.UTF-8
WORKDIR /src
COPY native/CMakeLists.txt native/
COPY native/cmake native/cmake
COPY native/src native/src
COPY native/web native/web
ARG CR_BUILD_JOBS=
RUN cmake -S native -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
    && cmake --build /build ${CR_BUILD_JOBS:+-j "$CR_BUILD_JOBS"} --target cernere-server cernere-migrate cernere-admin cernere-private-owner \
    && strip /build/bin/cernere-*

FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates libssl3t64 libpq5 libcrypt1 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /build/bin/ /usr/local/bin/
COPY migrations /app/migrations
ARG CERNERE_REVISION=unknown
LABEL org.opencontainers.image.source="https://github.com/LUDIARS/Cernere" org.opencontainers.image.revision="$CERNERE_REVISION"
WORKDIR /app
# 記録は /app/logs に書く。書き込みはここだけなので、ほかは読み取り専用で動かせる。
RUN mkdir -m 1777 logs
USER 65532:65532
STOPSIGNAL SIGTERM
CMD ["cernere-server"]
