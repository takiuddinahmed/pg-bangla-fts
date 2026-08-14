# Build+test image for the PostgreSQL extension.
# ARG lets the same file cover every supported major, which is how the CI
# matrix stays honest rather than testing one version and hoping.
ARG PGMAJOR=18
FROM postgres:${PGMAJOR}
ARG PGMAJOR=18

RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential \
      postgresql-server-dev-${PGMAJOR} \
      libicu-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
