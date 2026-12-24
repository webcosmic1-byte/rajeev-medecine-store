# Westaar Medicine Store — build + run (C++17 + libpq)
FROM debian:bookworm-slim AS build

RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ make libpq-dev ca-certificates \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY server.cpp Makefile ./
COPY vendor ./vendor
RUN make

FROM debian:bookworm-slim

# curl is used by the server to call the Brevo/Resend HTTPS API for order emails
RUN apt-get update \
 && apt-get install -y --no-install-recommends curl ca-certificates libpq5 tzdata \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=build /src/westaar-server /app/westaar-server
COPY public ./public
COPY data/products.json ./data/products.json
COPY .env ./.env

ENV PORT=8080 \
    DATA_DIR=/app/data \
    PUBLIC_DIR=/app/public

EXPOSE 8080
CMD ["/app/westaar-server"]
