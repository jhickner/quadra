FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential libpq-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY Makefile ./
COPY vendor vendor
COPY quadra quadra
COPY web web
COPY onto/schema.sql onto/schema.sql
RUN make quadra

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends libpq5 git ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY examples examples
COPY --from=build /app/build/bin/quadra /usr/local/bin/quadra
ENTRYPOINT ["quadra"]
CMD ["--help"]
