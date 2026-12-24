# LabelStation Web

Web interface for printing labels on Brother P-touch via LabelStation.

## Running locally

```bash
cd web
pnpm install
pnpm dev
```

By default, requests go to `http://labelstation.local`. You can override the address with an environment variable or a `.env` file (see `.env.example`):

```bash
NEXT_PUBLIC_LABEL_STATION_URL=http://192.168.1.50 pnpm dev
```

## Production build

`NEXT_PUBLIC_LABEL_STATION_URL` is inlined at build time, so pass it as a build argument:

```bash
docker build \
  --build-arg NEXT_PUBLIC_LABEL_STATION_URL=http://192.168.1.50 \
  -t labelstation-web web
```

```bash
docker run --rm -p 3000:3000 labelstation-web
```

## Checks

```bash
pnpm lint
pnpm typecheck
pnpm generate-api
```

`pnpm generate-api` regenerates `src/lib/api/types.d.ts` from `../firmware/assets/openapi.yaml`.
