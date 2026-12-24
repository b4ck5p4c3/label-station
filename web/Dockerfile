FROM node:22-slim
ENV NODE_ENV=production
RUN ["corepack", "enable"]
COPY ./package.json ./pnpm-lock.yaml ./
RUN ["pnpm", "install", "--frozen-lockfile"]
COPY . .
ARG NEXT_PUBLIC_LABEL_STATION_URL
RUN ["pnpm", "run", "build"]
CMD ["pnpm", "run", "start"]
