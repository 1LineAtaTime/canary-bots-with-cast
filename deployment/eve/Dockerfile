FROM node:24-bookworm-slim@sha256:115c0283a4266dd3efe6c0cd3841738842d8fd66fb8b4fd2eebbaee2ff7d27b8 AS base
ENV DO_NOT_TRACK=1 EVE_TELEMETRY_DISABLED=1 VERCEL_TELEMETRY_DISABLED=1
WORKDIR /app
RUN chown node:node /app

FROM base AS python
RUN apt-get update && apt-get install -y --no-install-recommends python3-venv ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && python3 -m venv /opt/venv
RUN /opt/venv/bin/pip install --no-cache-dir --no-deps --index-url https://download.pytorch.org/whl/cpu 'torch==2.9.1+cpu'
RUN /opt/venv/bin/pip install --no-cache-dir 'torch==2.9.1+cpu' 'transformers==4.57.6' 'numpy==2.4.1' \
    && /opt/venv/bin/pip check
ENV PATH=/opt/venv/bin:$PATH

FROM base AS build
USER node
COPY --chown=node:node package*.json ./
RUN npm ci --ignore-scripts --no-audit --no-fund
COPY --chown=node:node . .
RUN ./node_modules/.bin/eve build && mkdir -p /app/.eve/.workflow-data

FROM python AS service
ARG REVISION
RUN test -n "$REVISION"
LABEL org.opencontainers.image.revision=$REVISION
COPY --chown=node:node --from=build /app /app
USER node
ENV NODE_ENV=production HOME=/home/node EVE_FEED_DIR=/feed WORKFLOW_LOCAL_BASE_URL=http://127.0.0.1:3000
HEALTHCHECK --start-period=25s --interval=20s --timeout=6s --retries=3 CMD ["node","tools/consultar.mjs","--health"]
CMD ["node","tools/iniciar.mjs"]
