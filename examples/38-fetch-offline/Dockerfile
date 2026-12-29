# The dependencies are downloaded in a layer of their own, which is only made again when
# cx.toml or cx.lock changes, not with every change in src/. Run `cx fetch` once before, so
# that there is a cx.lock (in a real project it's committed):
#
#   cx fetch && docker build -t fetch-offline . && docker run --rm fetch-offline 2026
# `cx fetch` needs cx 1.6.0 or newer.
FROM ghcr.io/akj7/cx AS build
WORKDIR /src
# This example's registry is a directory; with a real one, cx.toml and cx.lock are enough.
COPY .cx .cx
COPY registry registry
COPY cx.toml cx.lock ./
RUN cx fetch --locked
COPY src src
RUN cx build --release --offline --locked

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends libstdc++6 && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/target/release/fetch_offline /usr/local/bin/
ENTRYPOINT ["fetch_offline"]
