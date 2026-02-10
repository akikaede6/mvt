FROM mcr.microsoft.com/devcontainers/base:0-bullseye AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    pkg-config \
    libsqlite3-dev \
    libssl-dev \
    zlib1g-dev \
    ca-certificates \
  && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
RUN cmake --build build -j

FROM mcr.microsoft.com/devcontainers/base:0-bullseye AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    libsqlite3-0 \
    libssl1.1 \
    zlib1g \
    ca-certificates \
  && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=build /src/build/mvt_server /app/mvt_server

RUN mkdir -p /data/images

EXPOSE 8080

ENTRYPOINT ["/app/mvt_server"]
CMD ["--bind","0.0.0.0","--port","8080","--db","/data/mvt.db","--data-dir","/data"]
