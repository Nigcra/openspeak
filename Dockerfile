# The server with its web interface. See compose.yaml for how to run it.
FROM node:26-trixie-slim AS web
WORKDIR /src/web
COPY web/package.json web/package-lock.json ./
RUN npm ci --ignore-scripts --no-audit --no-fund
COPY web ./
RUN npm run build

FROM rust:1.100-slim-trixie AS server
WORKDIR /src
COPY server server
COPY --from=web /src/web/dist web/dist
RUN cd server && cargo build --release --locked --package openspeak-server
# Where the database file goes, owned by the user that runs the server.
RUN mkdir /data

# No shell and no package manager; runs as an ordinary user.
FROM gcr.io/distroless/cc-debian13:nonroot
LABEL org.opencontainers.image.title="OpenSpeak server" \
      org.opencontainers.image.licenses="AGPL-3.0-only"
COPY --from=server /src/server/target/release/openspeak-server /usr/local/bin/
COPY --from=server --chown=nonroot:nonroot /data /data
WORKDIR /data
VOLUME /data
ENV OPENSPEAK_LISTEN=0.0.0.0:9870 \
    OPENSPEAK_DATABASE_URL=sqlite:///data/openspeak.db
EXPOSE 9870/tcp 9871/udp 9872/udp 9880-9979/udp
ENTRYPOINT ["openspeak-server"]
