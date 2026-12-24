# LabelStation Web

Веб-интерфейс для печати наклеек на Brother P-touch через LabelStation.

## Запуск

```bash
cd web
pnpm install
pnpm dev
```

По умолчанию запросы идут на `http://labelstation.local`. Адрес можно переопределить:

```bash
NEXT_PUBLIC_LABEL_STATION_URL=http://192.168.1.50 pnpm dev
```

Для сборки статики:

```bash
pnpm build
```

Готовый сайт окажется в `web/out/` (Next.js `output: 'export'`).

## Проверки

```bash
pnpm lint
pnpm typecheck
pnpm generate-api
```

## Что внутри

- `src/lib/labels/templates.ts` — макеты из `re/our layouts/*.lbx` и текстовый/QR шаблоны.
- `src/lib/labels/render.ts` — публичный фасад отрисовки превью и сборки 1-битного bitmap для `/peetouch/print?format=bitmap` (180 dpi, ширина из статуса принтера, лимит тела 64 КБ).
- `src/lib/api/client.ts` — `openapi-fetch`-клиент к `/peetouch/status` и `/peetouch/print`.
- `src/app/page.tsx` — тонкая обёртка; UI разбит на компоненты в `src/components/label-station/`, логика печати и статуса — в `src/hooks/use-label-printer.ts`.
- `src/lib/labels/*` — константы, отрисовка элементов, текстовая лента, растрирование и расчёт размера наклейки.

При несовпадении ширины установленной ленты с макетом первое нажатие «Печать» включает подтверждение, второе — отправляет наклейку на печать. Если P-touch недоступен, кнопка заблокирована.
