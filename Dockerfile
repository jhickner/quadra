FROM python:3.13-slim AS engine
RUN apt-get update && apt-get install -y --no-install-recommends build-essential libpq-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY Makefile ./
COPY vendor vendor
COPY engine engine
RUN make engine

FROM python:3.13-slim
RUN apt-get update && apt-get install -y --no-install-recommends libpq5 git && rm -rf /var/lib/apt/lists/*
COPY --from=ghcr.io/astral-sh/uv:latest /uv /usr/local/bin/uv
WORKDIR /app
ENV UV_PROJECT_ENVIRONMENT=/app/.venv UV_LINK_MODE=copy PATH=/app/.venv/bin:$PATH ONTO_ENGINE=/app/build/bin/onto-engine
COPY pyproject.toml uv.lock ./
RUN uv sync --frozen --no-dev --no-install-project
COPY onto onto
COPY web web
COPY examples examples
RUN uv sync --frozen --no-dev
COPY --from=engine /app/build/bin/onto-engine /app/build/bin/onto-engine
ENTRYPOINT ["data-graph-server"]
CMD ["--help"]
