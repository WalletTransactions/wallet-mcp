# wallet-mcp

MCP-сервер стека WalletTransactions: спрашивать про свои кошельки обычными
словами из LM Studio, а позже из любого MCP-клиента (Claude Code, Claude
Desktop). Модель приносит клиент, сервис только исполняет инструменты.
Change — [`openspec/changes/add-mcp-read-tools`](openspec/changes/add-mcp-read-tools/).

```
MCP-клиент ─ Bearer wmcp_… ─> wallet-gateway ─ /api/mcp/ ─> wallet-mcp ─ JWT ─> wallet-report
wallet-ai  ─ Bearer JWT (aud wallet-mcp) ────────────────────>    │
                                                                  ├─ POST /internal/mcp/token ─────> google-auth
                                                                  └─ POST /internal/token/exchange ─> google-auth
```

**Только чтение.** Данные берутся из wallet-report токеном пользователя.
У сервиса нет своей базы, прав на базу кошелька и инструментов записи.
Суммы считает SQL в wallet-report. Сервис только сводит готовые строки,
например в итог по выбранным категориям, и делает это точной десятичной
арифметикой, а не `double`.

## Доступ

- Каждый запрос к `/api/mcp/`, включая `initialize` и уведомления, несёт
  `Authorization: Bearer <токен>` одного из двух видов (вид — по префиксу):
  - **`wmcp_…`** — персональный токен из веб-кабинета (google-auth
    `POST /auth/mcp-tokens`, change `add-mcp-personal-tokens`). Так
    подключаются LM Studio и другие MCP-клиенты;
  - **JWT для wallet-mcp** — RS256 от google-auth с `aud` ∋ `wallet-mcp` и
    `scope` ∋ `mcp:read`. Его получает обменом wallet-ai (чат), change
    `add-jwt-access`. Сервис проверяет подпись по JWKS google-auth
    (`AUTH_SERVICE_URL/.well-known/jwks.json`, ключи грузятся при первом JWT),
    `iss`, `aud`, `scope` и `exp` локально и только потом идёт в google-auth.
    JWT веб-сессии (`aud` без `wallet-mcp`) получает `401` без обмена.
    Приём JWT включается переменной `AUTH_EXCHANGE_SECRET`.
- Предъявленный токен в wallet-report не уходит. Сервис получает свой JWT
  для wallet-report (aud `wallet-report`, scope `reports:read`, до 300 с):
  для `wmcp_…` — `POST /internal/mcp/token`, для JWT — обменом RFC 8693
  `POST /internal/token/exchange` (actor `wallet-mcp`,
  `audience=wallet-report`, `X-Service-Secret` из `AUTH_EXCHANGE_SECRET`).
  Ручки служебные: гейтвей их не проксирует. JWT кешируется в памяти по
  SHA-256 предъявленного токена, пока до `exp` больше 30 с; для входящего JWT
  запись не живёт дольше его собственного `exp`. Сам токен сервис не хранит,
  подпись JWT для wallet-report не проверяет (это делает wallet-report).
- Отказы: нет токена, токен не `wmcp_…` и не годный JWT для wallet-mcp,
  google-auth ответил `401` на `/internal/mcp/token` или `400` на обмен —
  `401 {"error":"invalid_token","message":"MCP-токен недействителен или истёк — выпустите новый в веб-кабинете: Настройки → Устройства"}`
  с `WWW-Authenticate: Bearer`. google-auth недоступен — `503`. Неверный
  `AUTH_EXCHANGE_SECRET` (google-auth: `401 invalid_client`) — тоже `503` и
  ошибка `token_exchange_invalid_client` в журнале: это конфигурация, а не
  токен. Если wallet-report ответил `401` на JWT из кеша, сервис один раз
  меняет токен заново и повторяет вызов.
- Отзыв MCP-сессии в «Моих устройствах» действует не позже чем через 5 минут:
  столько живёт уже выданный JWT.
- `Mcp-Session-Id` выдаётся на `initialize` и личность не подтверждает.
  Сессий сервис не хранит, поэтому рестарт клиентов не разрывает.
- У инструментов нет параметров `user_id`/`ledger_id`/`as_user_id`: такой
  аргумент — ошибка `-32602`.

## Эндпоинты

| Метод | Путь | Что |
| --- | --- | --- |
| POST | `/api/mcp/` | JSON-RPC 2.0: `initialize`, `ping`, `tools/list`, `tools/call`; уведомления — `202` без тела |
| GET, DELETE | `/api/mcp/` | `405`: потока (SSE) и сессий нет |
| GET | `/healthz` | `{"status":"ok"}`, зависимости не проверяет, в access-лог не пишется |
| GET | `/version` | `{service, version, build, git_commit, started_at}`: `build` — тег образа (`APP_BUILD`, без него `<VERSION>-dev`), `started_at` — время запуска, UTC |
| GET | `/metrics` | Prometheus, в access-лог не пишется |
| GET | `/openapi.yaml`, `/docs` | спецификация и Swagger UI (вендоренный, без CDN) |

Порядок проверок на `POST /api/mcp/`: тело больше 64 КБ — `413` (до
аутентификации); токен (`401`/`503`); заголовок `MCP-Protocol-Version` с
незнакомой версией — `400`; разбор JSON-RPC. Ошибки протокола приходят с
HTTP `200`: `-32700` (не JSON), `-32600` (не JSON-RPC 2.0, батч), `-32601`
(неизвестный метод), `-32602` (неизвестный инструмент, аргументы не по
схеме). Путь без завершающего `/` не обслуживается.

Версии протокола MCP: `2025-11-25`, `2025-06-18`, `2025-03-26`. Сервис
отвечает той, что запросил клиент, иначе `2025-11-25`. Ревизия
`2026-07-28` (без `initialize`, `server/discover`) не поддерживается.
Клиент, умеющий обе, получает `400` на незнакомый `MCP-Protocol-Version` и
переходит на рукопожатие.

## Инструменты

Аргументы — имена, а не uuid. Имя сравнивается без учёта регистра, `ё` = `е`:
сначала точное совпадение, затем уникальный префикс. Неоднозначное или
ненайденное имя — `isError` со списком, чтобы модель переспросила. `"*"` в
`wallets`, `categories`, `exclude_categories` или в `wallet` — «все»: параметр
снимается, как будто его не передали (change `add-wildcard-names`, issue #39).
Даты —
`ГГГГ-ММ-ДД`, обе границы периода включаются. `currency` (ISO) необязателен:
по умолчанию берётся первая подходящая из: `preferred_eq_currency` справочника
`/api/reports/currencies` (валюта, выбранная пользователем в настройках веба),
`EUR` (если он есть и не скрыт из эквивалента), валюта первого кошелька
справочника (change `user-eq-currency`). Справочник валют кешируется 60 с, так
что новый выбор доходит до MCP не позже чем через минуту; если wallet-report его
не отдал, считается в валюте первого кошелька. Каждый ответ —
компактный JSON с `period` и `currency`, по которым он посчитан. Суммы —
строки, по `precision` валюты.

| Инструмент | Аргументы | Ответ | wallet-report |
| --- | --- | --- | --- |
| `ledger_overview` | — | `today`, `weekday`, `data_period{from, to}` (от первой операции до сегодня, не длиннее 36 месяцев; без операций `null`), `operations_count`, `wallets[{name, currency}]`, `currencies[]`, `default_currency` (та же валюта по умолчанию), `hint` | `data-range`, `accounts`, `currencies` |
| `list_wallets` | `currency?` | `wallets[{name, currency, balance, type, asset_type?}]` (`type` — `liquid`/`asset`; долговых кошельков нет), `total` (только ликвидные), `total_scope: "liquid"`, `hint`, `incomplete`, `date` | `accounts`, `balance?date=<завтра>` |
| `list_categories` | — | `categories[]` без системных и архивных | `accounts` |
| `spending_by_category` | `from`, `to`, `categories?`, `exclude_categories?`, `compare_from?`, `compare_to?`, `currency?` | `rows[{category, amount, amount_before?, delta?, count, avg_per_month, count_before?, avg_per_month_before?, similar?}]`, `total`, `total_before?`, `incomplete`, `count`, `months`, `avg_per_month`, `count_before?`, `months_before?`, `avg_per_month_before?` | `expense-structure` ×1 или ×2 |
| `spending_by_category_by_month` | `from`, `to`, `categories?`, `exclude_categories?`, `months_of_year?`, `currency?` | `rows[{category, amount, count, avg_per_month, by_month?, similar?}]`, `months_of_year?`, `total`, `count`, `months`, `avg_per_month`, `incomplete` | `expense-by-category-by-month` ×1 |
| `income_expense_by_month` | `from`, `to`, `currency?` | `months[{month, income, expense}]`, `incomplete` | `income-expense-by-month` |
| `balance` | `wallet?`, `date?`, `currency?` | как `list_wallets` на конец дня `date`; с `wallet` — `total_scope: "wallet"` и без `hint` | `balance?date=<date+1>` |
| `search_operations` | `from?`, `to?`, `text?` (массив вариантов), `exclude_text?` (массив вариантов), `categories?`, `exclude_categories?`, `wallets?`, `counterparty?`, `kind?` (`expense`/`income`/`transfer`/`debt`/`any`), `limit?`, `cursor?`, `currency?` | `operations[{date, kind, amount, currency, category, wallet \| from, to, comment}]`, `has_more`, `next_cursor?`, `total`, `count`, `incomplete`, `kind`, `summary{first_date?, last_date?, avg_interval_days?, by_category[{category, count, total}]}`, `other_matches?[{category, count, total}]`, `outside_wallets?{count, total}` | `operations` с `category_uuid`/`exclude_category_uuid`/`wallet_uuid`/`kind`/`q` и `exclude_q` (повторённые)/`summary=true`/`limit`/`cursor_date`+`cursor_uuid` |
| `list_assets` | `from?`, `to?`, `currency?` | `assets[{name, asset_type, currency, is_archived, include_in_net_worth, value, invested, revaluation_total, revaluation_period, return_pct, value_eq, invested_eq, revaluation_total_eq, revaluation_period_eq}]`, `totals{value_eq, invested_eq, revaluation_total_eq, revaluation_period_eq}`, `incomplete`, `period`, `currency` | `assets` |
| `list_debts` | `from?`, `to?`, `counterparty?`, `include_zero?`, `currency?` | `counterparties[{name, is_archived, direction, balance_eq, incomplete, accounts[{name, currency, is_archived, direction, due_date, comment?, balance_from, inflow, outflow, balance_to, balance_to_eq}]}]`, `receivable_eq`, `payable_eq`, `balance_eq`, `incomplete`, `period`, `currency` | `debts`, `counterparties` |
| `list_counterparties` | `include_archived?` | `counterparties[{name, comment?, is_archived?}]` | `counterparties` |
| `net_worth` | `date?`, `currency?` | `liquid`, `assets`, `net_worth`, `receivable`, `payable`, `with_debts`, `incomplete`, `assets_incomplete`, `debts_incomplete`, `date`, `currency`, `hint` | `balance?date=<date+1>` |
| `net_worth_history` | `from`, `to`, `step` (`month`/`year`), `currency?` | `buckets[{bucket_start, bucket_end, liquid, assets, net_worth, receivable, payable, with_debts, incomplete, assets_incomplete, debts_incomplete}]`, `step`, `period`, `currency`, `hint` | `balance-series` |
| `ask_docs` | `question` (до 1000 символов) | `answer`, `sources[{repo, capability, heading}]` — как есть от wallet-docs; данных кошелька не читает. Только при заданном `WALLET_DOCS_URL` | `POST {WALLET_DOCS_URL}/api/docs/ask` (wallet-docs) |

Детали:

- **`ledger_overview`.** Вызывается первым, если период в вопросе не назван:
  отдаёт сегодняшнюю дату и `data_period`, чтобы модель не переспрашивала
  период. Описания `spending_by_category`, `spending_by_category_by_month`,
  `income_expense_by_month` и `search_operations` начинаются с «Период не
  назван — сначала вызови ledger_overview.» — описания доходят до модели в
  любом клиенте, в отличие от `instructions` (LM Studio их не показывает).
  Нужен wallet-report с `GET /api/reports/data-range`; без него инструмент
  отвечает «Отчёты временно недоступны».
- **Капитал и долги** (change `add-capital-and-debt-tools`). Все пять
  инструментов — тонкие обёртки над готовыми отчётами wallet-report: суммы
  считает SQL, сервис их только форматирует по `precision`. `type` кошелька в
  `list_wallets`/`balance` — `liquid` или `asset` (`asset_type`: `real_estate`,
  `vehicle`, `other`); долговые кошельки справочник счетов (`resolver`) не
  отдаёт, их остатки — в `list_debts`. `total` у `list_wallets`/`balance` —
  только ликвидные кошельки (`total_scope`), всё вместе даёт `net_worth`:
  `net_worth` — ликвидные плюс активы с `include_in_net_worth` (без долгов),
  `with_debts` — ещё и долги: `net_worth + receivable − payable`, считается в
  MCP (`with_debts_eq` wallet-report — это ликвидные плюс долги, без активов).
  `list_assets` и
  `list_debts` без `to` берут сегодня (`MCP_TZ`), без `from` — 1 января года
  `to`. `list_debts`: `direction` — `owed_to_me` (остаток больше нуля, должны
  мне), `i_owe` или `settled`; закрытые долги без движения за период скрыты,
  `include_zero: true` их показывает; с `counterparty` итоги ответа считаются
  по одному контрагенту (точной десятичной арифметикой по `balance_to_eq`
  кошельков, кошелёк без курса в итог не входит и ставит `incomplete`), без
  него — общие итоги отчёта. `net_worth_history` — `month` или `year`, не
  больше 60 бакетов. Имена контрагентов — по тем же правилам, что кошельки
  (регистр, `ё` = `е`, точное, затем уникальный префикс, `"*"` — все,
  архивные участвуют), справочник — `counterparties?include_archived=true`,
  кеш 60 с. `search_operations` с `kind: "debt"` — выдача и возврат долга
  (прямая проводка с долговым кошельком), `total` без знака; `counterparty`
  превращается в `wallet_uuid` долговых кошельков контрагента, вместе с
  `wallets` — `isError` «Задайте wallets или counterparty, не оба.»,
  контрагент без долговых кошельков — `count: 0` без обращения к
  wallet-report. Старый wallet-report без этих отчётов и итогов — «Отчёты
  временно недоступны», остальные инструменты не затронуты.
- **`ask_docs`.** Необязательный четырнадцатый инструмент: ответ на вопрос «как
  работает система, приложение или MCP» по OpenSpec-спекам сервиса
  wallet-docs. Без `WALLET_DOCS_URL` его нет в `tools/list`, `tools/call` с
  этим именем — `-32602`, остальные тринадцать работают как прежде. Для вызова
  сервис берёт у google-auth отдельный JWT (`aud` = `wallet-docs`, `scope` =
  `docs:ask`, кеш отдельный от JWT для wallet-report); область разделов
  определяет wallet-docs по JWT, у инструмента нет аргументов области.
  Отказы — `isError` с текстами: «Слишком много вопросов, повторите через N
  с.» (6 в минуту на пользователя, общий лимит с вебом), «Справка временно
  недоступна, попробуйте позже.», «Справка недоступна для этого токена.»,
  «Вопрос не принят: …», «Вопрос пустой.». Текст вопроса и ответа в журнал и
  метрики не пишется: в `mcp_tool_call` только `sources` (число источников).
  Время ответа на test (замер 2026-11-13, 10 вопросов): p50 6.0 с, p95 8.1 с,
  максимум 9.2 с — при таймауте чтения 25 с и таймауте гейтвея 30 с.
  Выбор инструмента в чате wallet-ai (gemma, 8 ГБ; замер 2026-11-13, test, 5+5
  вопросов): «сколько потратил» — инструмент данных в 4 из 5 случаев, справка
  ни разу не вызвана; «как работает» — `ask_docs` в 2 из 5, ещё в 3 модель
  отвечает по памяти без справки (источников нет — ответу верить нельзя).
  Описание инструмента модель читает, но надёжно не выбирает: усиливать
  подсказку в wallet-ai (системный промпт), а не расширять описание.
  Порядок включения: google-auth `docs-mcp-audience` → wallet-docs
  `mcp-scope` → wallet-mcp → `WALLET_DOCS_URL` в окружении последним.
- **`spending_by_category`.** С `categories` в ответе только эти строки.
  Категория без трат даёт сумму `0.00` (по `precision` валюты). `total` — точная сумма строк, строка
  без курса в него не входит и ставит `incomplete: true`. Без `categories`
  `total` берётся из `total_eq` wallet-report. Сравнение периодов делается
  вторым вызовом `expense-structure`: ответ с `cmp_*` даёт доли, но не суммы.
  `exclude_categories` — все категории, кроме перечисленных, `total` — точная
  сумма оставшихся строк. `count` — `op_count` wallet-report (у wallet-report
  без него — `null`). `months` — делитель среднего: сумма долей месяцев
  периода по дням («2024-11-05..2026-11-04» — `24.00`), `avg_per_month` —
  сумма / `months`, точной десятичной арифметикой. С периодом сравнения — то
  же с суффиксом `_before`: периоды разной длины сравниваются по среднему.
- **`spending_by_category_by_month`.** Матрица «категория × месяц» из
  `expense-by-category-by-month`; период — не длиннее 36 задетых месяцев.
  `months_of_year` (1..12 без повторов) оставляет только эти месяцы года:
  суммы, `count`, `by_month` и `months` считаются по ним, так что «лето» и
  «остальные месяцы» с одним периодом в сумме дают итог без фильтра.
  `by_month` («ГГГГ-ММ» → сумма, только непустые месяцы) — только при
  `categories`: без фильтра ответ на 90 категорий × 36 месяцев не влез бы в
  контекст маленькой модели. Без `categories`, `exclude_categories` и
  `months_of_year` `total` — `total_eq` wallet-report, иначе точная сумма
  строк.
- **`similar` у обоих инструментов.** Если выбранная через `categories`
  категория дала `amount` ровно `0`, её строка получает `similar` — массив
  `{category, amount, count}` по категориям той же темы, где расход в периоде
  есть (`count` — `null` у wallet-report без `op_count`). Не больше пяти, по
  убыванию суммы; выбранных и исключённых категорий там нет; у помесячного
  инструмента суммы — за выбранные `months_of_year`. Нет похожих или тема не
  определена — `similar: []` («проверено, ничего нет»); у строк с расходом и
  без `categories` поля нет. Тема — встроенная таблица групп слов
  (`src/category_themes.cpp`: кафе и рестораны, продукты, транспорт и такси,
  аптека и врач; регистр, `ё` = `е`, `é` = `e`; «кафе» и `bar` — только
  целиком, «ресторан» и `restaurant` — как основа). Это подсказка про ответ, а
  не поиск имени: `resolve_name` не меняется, «кафе» по-прежнему не находит
  `Café`. Суммы — значения wallet-report, сервис их только сравнивает.
- **`categories` и `exclude_categories`** вместе — `isError` «Задайте
  categories или exclude_categories, не оба.».
- **`balance`, `list_wallets`.** Баланс на конец дня запрашивается как
  `/balance?date=<следующий день>`, потому что граница там не включается.
  «Сегодня» считается в поясе `MCP_TZ`. Итог всех кошельков — `total_eq`
  wallet-report. В нём есть и архивные кошельки, как в вебе.
- **`search_operations`.** `kind` по умолчанию `expense`, `total` при этом
  неотрицательный. `exclude_categories` уходит в `exclude_category_uuid` и
  считается фильтром — итог есть и при `any`. `kind: "any"` снимает фильтр типа, и тогда `total` —
  сальдо: доходы минус расходы, прямые переводы не входят. `total` и
  `count` — по всем подходящим операциям периода (SQL), а не только по
  показанным. При `any` без других фильтров итога нет. `limit` — 1..50, по
  умолчанию 20. Комментарий обрезается до 120 байт. Если фильтр ушёл, а
  итога в ответе нет (wallet-report без фильтров ленты), инструмент
  отвечает «Отчёты временно недоступны».
  `text` — массив до 10 вариантов (каждый до 100 символов): подходит
  комментарий с любым из них («стриж», «парикмах», «barber» одним вызовом).
  `exclude_text` — тот же формат, обратный смысл: операция, где комментарий
  содержит любой из вариантов, не попадает ни в список, ни в `total`,
  `count` и `summary` («стриж» без «машинк»); пустой комментарий не исключается.
  `summary` при любом фильтре считает wallet-report по всем подходящим
  операциям периода: `first_date`, `last_date`, `by_category` (до 20 строк по
  убыванию суммы, при обрезании `by_category_truncated: true`; переводы и
  долги без категории не показываются) и `avg_interval_days` —
  `(last_date − first_date) / (count − 1)` с одним знаком, только при
  `count` ≥ 2 (деление двух значений ответа, как `avg_per_month`).
  `other_matches` — при `text` + `categories`: категории вне `categories`, где
  комментарий тоже совпал с `text` (пустой массив — «проверено, нет»).
  `outside_wallets` — при `wallets`, когда на первой странице ничего не
  нашлось: второй запрос `operations` без `wallet_uuid` и `summary`, с
  `limit=1`, даёт `count` и `total` таких же операций во всех кошельках
  (`count: 0` — «нет и в других»). Нет итога или wallet-report не ответил —
  поля нет, основной ответ без ошибки.
  `exclude_text` требует wallet-report с `summary` (при его отсутствии в
  ответе — «Отчёты временно недоступны», а не неотфильтрованная сумма).
  Варианты уходят повторённым `q`; пустые после trim и повторы
  отбрасываются; операция под двумя вариантами в `total`/`count` входит
  один раз — это считает SQL (wallet-api 000032), а не сервис.
  При `has_more: true` в ответе есть `next_cursor` — строка
  `«<дата>|<uuid>»` из `next_cursor_date`/`next_cursor_uuid` wallet-report;
  её передают в `cursor` с теми же остальными аргументами. `total` и `count`
  на любой странице одинаковые. Курсор не той формы — `isError` «cursor
  неверен: передайте next_cursor из прошлого ответа без изменений.» до
  обращения к wallet-report; `has_more` без курсора в ответе wallet-report —
  «Отчёты временно недоступны».
  Период необязателен: без `to` — по сегодня в поясе `MCP_TZ`, без `from` — с
  начала истории (в wallet-report уходит `1900-01-01`, в ответе
  `period.from: null`). Так вопросы «когда последний раз…» решаются одним
  вызовом без даты от модели: LM Studio не передаёт модели `instructions`
  со строкой «Сегодня …», и маленькая модель подставляла выдуманную дату.
  `from` позже сегодня без `to` — «Период неверен: from (…) позже to (…).».
- **Ошибки.** Аргумент не по `inputSchema` (лишний ключ, неверный тип, вне
  enum или диапазона, повтор в `months_of_year`) — JSON-RPC `-32602`. `null` у необязательного
  аргумента считается отсутствием. Ошибка смысла — `isError: true` с
  текстом: дата не существует, `from` позже `to`, задана одна граница
  сравнения, имя не найдено или неоднозначно, неизвестная валюта, заданы
  оба списка категорий, помесячный период длиннее 36 месяцев, «В периоде нет
  выбранных месяцев.», «Кошельков
  пока нет — заведите их в приложении.». wallet-report не ответил или
  ответил не `200`/`401` — «Отчёты временно недоступны, попробуйте позже.».

Справочник счетов и валют кешируется на 60 с по хэшу токена. Если имя не
найдено, справочник перечитывается один раз: категорию могли только что
завести в приложении.

## Взаимный TLS к google-auth (необязательно)

Change `add-internal-mtls` (wallet-infra). Заданы `TLS_CERT`, `TLS_KEY`, `TLS_CA`
(сертификат wallet-mcp и корень CA контура; все три или ни одной) — оба вызова к
google-auth (`/internal/mcp/token` и `/internal/token/exchange`) идут на служебный TLS-порт
по `https` с клиентским сертификатом, CN которого — `wallet-mcp`. Сервер проверяется по CA
контура и по имени из `AUTH_INTERNAL_URL` (`https://google-auth-internal:8443`). Не
заданы — обычный HTTP, как раньше. Задано не всё или файлы нечитаемы — ошибка старта.
Для `/internal/mcp/token` секрета нет, поэтому сертификат — единственная проверка вызывающего
сервиса. JWKS по-прежнему берётся с публичного `AUTH_SERVICE_URL`. Для сборки нужен
`CPPHTTPLIB_OPENSSL_SUPPORT` (включён в CMake).

## Переменные окружения

| Переменная | По умолчанию | Что |
| --- | --- | --- |
| `AUTH_SERVICE_URL` | — (обязательна) | google-auth по сети контура: `POST /internal/mcp/token`, `POST /internal/token/exchange`, JWKS |
| `AUTH_EXCHANGE_SECRET` | пусто | `X-Service-Secret` wallet-mcp для обмена JWT (секрет `wallet-mcp` в `TOKEN_EXCHANGE_SECRETS` google-auth). Пусто — приём JWT выключен, в логе старта `JWT access disabled (AUTH_EXCHANGE_SECRET empty)`, `wmcp_…` работает |
| `WALLET_REPORT_URL` | — (обязательна) | wallet-report напрямую, не через гейтвей |
| `WALLET_DOCS_URL` | пусто | wallet-docs напрямую (`http://wallet-docs:8089`). Пусто — инструмента `ask_docs` нет, в логе старта `docs tool disabled (WALLET_DOCS_URL empty)` |
| `PORT` | `8088` | |
| `HOST` | `127.0.0.1` | в контейнере — `0.0.0.0` |
| `MCP_TZ` | `UTC` | пояс IANA для «сегодня»; неизвестный — сервис не стартует |
| `LOG_DIR` | stdout | папка — файл на день |
| `LOG_LEVEL` | `debug` | `error`/`warn`/`info`/`debug` |

Без обязательной переменной сервис пишет `<KEY> must be set — …` и
завершается с кодом `1`. `.env` в рабочей директории читается при старте,
переменные окружения процесса приоритетнее. Пример — `.env.example`.

Таймауты: google-auth — соединение 3 с, ответ 5 с. wallet-report — 5 с и
15 с (`clients/reports_client` из wallet-common). wallet-docs — 3 с и 25 с. Гейтвей ждёт 30 с.

## Логи и метрики

JSON-логи (`util/log` wallet-common) с `trace_id` из `X-Trace-Id`, сервис
свой не порождает. На вызов инструмента — строка `mcp_tool_call` с
`user_id`, `tool`, `result`, `credential` и `duration_ms`. В
`request_finished` запроса к `/api/mcp/` — `credential` (`pat` для `wmcp_…`,
`jwt` для JWT) и для JWT `actor` — цепочка `act` через запятую (из чата —
`wallet-ai`). Аргументы, суммы, имена счетов, комментарии, тела запросов и
ответов, токены и их хэши в лог не пишутся. Отказ по токену —
`mcp_auth_rejected` с причиной (`missing`/`format`/`google_auth`/
`wallet_report`, для JWT — `jwt_malformed`/`jwt_unknown_key`/`jwt_signature`/
`jwt_expired`/`jwt_wrong_audience`/`jwt_insufficient_scope`/… ).

Метрики:

- `build_info`, `http_requests_total`, `http_request_duration_seconds`;
- `mcp_tool_calls_total{tool,result,credential}` — `ok`/`tool_error`/`unavailable`, `pat`/`jwt`;
- `mcp_tool_duration_seconds{tool}`;
- `mcp_token_exchange_total{result,kind}` — `ok`/`invalid`/`unavailable`, `pat`/`jwt`;
- `mcp_token_cache_total{result}` — `hit`/`miss`;
- `mcp_reports_errors_total{kind}` — `network`, `http_<код>`.

Счётчики с несколькими лейблами — `src/metrics2.*`: `util/metrics`
wallet-common умеет только один лейбл.

## Сборка и тесты

```bash
docker build --target test -f Containerfile .                # юнит-тесты (ctest)
docker build --build-arg GIT_COMMIT=$(git rev-parse --short=8 HEAD) -t wallet-mcp .
```

`BUILD_JOBS` по умолчанию 3: C++-сервисы собираются по одному. Общий код
(`util/`, `expense/`, `clients/`) лежит в `third_party/wallet-common/`.
Это копия wallet-common: правится там и раскладывается
`wallet-common/scripts/vendor.sh`, сверка — `vendor.sh --check`.

Сквозная проверка на стенде — `scripts/smoke.sh`:

```bash
MCP_TOKEN=wmcp_… bash scripts/smoke.sh http://<хост>:8090/api/mcp/ 2026-09-01 2026-09-30
```

## Подключение LM Studio

`mcp.json` (Program → Install → Edit mcp.json):

```json
{
  "mcpServers": {
    "wallet": {
      "url": "http://<хост>:8090/api/mcp/",
      "headers": {"Authorization": "Bearer wmcp_…"}
    }
  }
}
```

Порт — контур, на котором выпущен токен (prod `:8090`, test `:8091`); `/` в
конце `url` обязателен. Готовый конфиг даёт веб: «Настройки» → «Устройства» →
«Подключить MCP-клиент» → «Скопировать конфиг». Несколько серверов — разные
ключи внутри `mcpServers`; одновременно включённые test и prod дают модели два
одинаковых набора инструментов — для работы держите включённым один.

**Проверено на живой LM Studio 2026-11-02** (задача 7.3, test):

- LM Studio 0.4.26, `initialize`: `protocolVersion` `2025-11-25`, `clientInfo`
  `lmstudio-mcp-server-session 1.0.0`; `tools/list` — шесть инструментов.
- Модель `google/gemma-4-e4b`. Вопрос «сколько я потратил на няню и еду в
  сентябре?» → `spending_by_category` с `from` 2026-09-01, `to` 2026-09-30 и
  `categories` «Няня», «Продукты» → ошибка инструмента со списком похожих
  (категории в кошельке — по-английски) → модель переспросила и вызвала с
  «Baby Sitter», «Groceries» → ответ «3503.22 EUR» (2899.00 + 604.22) совпал с
  `/api/reports/expense-structure` за тот же период.
- LM Studio шлёт `tools/list` повторно перед каждым ходом модели и
  `notifications/cancelled` между ходами — это нормально.

**Приёмка инструментов капитала и долгов 2026-12-06** (задача 7.3,
`add-capital-and-debt-tools`, test, `google/gemma-4-e4b`, v0.4.0-rc.1…rc.3).
Ответы сверены с результатом тех же инструментов и с `/api/reports/assets`,
`/debts`, `/balance` за тот же период:

| Вопрос | Инструмент | Итог |
|---|---|---|
| сколько стоит квартира | `list_assets` | верно, суммы до копейки |
| кто мне должен | `list_debts` | верно; в тексте утекло `owed_to_me` |
| сколько я должен Ивану | `list_debts` | верно («Ивана нет»), но долг на «Без имени» не назван |
| сколько я стою с долгами | `list_debts` вместо `net_worth` | **ошибка выбора, дважды** — после правки описаний тоже |
| как менялся мой капитал за год | `net_worth_history` | суммы верны; остановилась на конце ноября, `with_debts` пересказала с искажением |
| когда я давал Ивану в долг | `search_operations` | «Ивана нет» — верно; ошибка сервиса ниже скрывала бы любой ответ |

Ошибок выбора инструмента 1 вопрос из 6 (про «с долгами»), ошибок аргументов 1
(«Сане Смыслову» → «Сана Смыслов»: падеж; список «Есть: …» из ошибки
модель проигнорировала). Это ограничение модели, сервис не подгоняется.

Найдено в сервисе и исправлено:

- `with_debts` в `net_worth`/`net_worth_history` не включал активы
  (`with_debts_eq` wallet-report — ликвидные плюс долги). Теперь
  `net_worth + receivable − payable` считается в MCP: на test 439 283,19 €.
- `search_operations` с `counterparty` и `kind: "debt"` не находил закрытые
  долги: кошелёк закрытого долга архивный, а справочник счетов архивных не
  отдавал. Справочник читается с `include_archived=true`; резолверу имён
  уходят только живые строки. На test: Саня Смыслов — 30 операций, Андрей
  Козлов — 6.

## Минимум внешних зависимостей

Как у остальных сервисов: `httplib.h`, `nlohmann/json.hpp` и Swagger UI
вендорены в `third_party/`, юнит-тесты — на самодельном харнессе
`tests/test_framework.hpp`. Из системы нужен только OpenSSL.

## Взаимный TLS внутри контура (необязательно)

Change `add-internal-mtls` (wallet-infra, шаг 7). `INTERNAL_MTLS=true` (его задаёт `compose.mtls.yaml`, весь контур) вместе с `TLS_CERT`, `TLS_KEY`, `TLS_CA` включает mTLS на сервере сервиса: клиентский сертификат от CA контура обязателен, рукопожатие без него не завершается; вызовы к другим сервисам контура идут по https с сертификатом. Без `INTERNAL_MTLS` сервер остаётся обычным HTTP, как раньше (`TLS_*` сами по себе включают только mTLS к служебному порту google-auth). Неполные `TLS_*` или нечитаемые файлы — ошибка старта. Подробнее — `wallet-infra/infra/env/README.md`, «mTLS внутри контура».

## Артефакт для Raspberry Pi

Тег `vX.Y.Z-rc.N` публикует не только образ, но и пакет
`ghcr.io/wallettransactions/wallet-mcp-armv6` с бинарником под ARMv6 (Pi 1 B),
финальный тег копирует его без пересборки. Собирает общий workflow
`service-armv6.yml` в wallet-infra, ставит на Pi `infra/rpi/install.sh` там же.
