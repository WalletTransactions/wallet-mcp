## MODIFIED Requirements

### Requirement: Состав инструментов
`tools/list` SHALL возвращать тринадцать инструментов кошелька:
`ledger_overview`, `list_wallets`, `list_categories`, `spending_by_category`,
`spending_by_category_by_month`, `income_expense_by_month`, `balance`,
`search_operations` и пять инструментов капитала и долгов (спека
`capital-and-debts`): `list_assets`, `list_debts`, `list_counterparties`,
`net_worth`, `net_worth_history` — и, только если задан `WALLET_DOCS_URL`,
четырнадцатый: `ask_docs` (спека `docs-lookup`). У каждого есть описание на
русском и `inputSchema` (JSON Schema, `additionalProperties: false`).
Инструментов, меняющих данные, нет; `ask_docs` данных кошелька не читает.

#### Scenario: Список
- **WHEN** `WALLET_DOCS_URL` пуст, клиент вызывает `tools/list`
- **THEN** в ответе тринадцать инструментов с этими именами, и ни один не создаёт, не меняет и не удаляет данные

#### Scenario: Список со справкой
- **WHEN** `WALLET_DOCS_URL` задан, клиент вызывает `tools/list`
- **THEN** в ответе четырнадцать инструментов: тринадцать прежних и `ask_docs`, ни один не меняет данные

### Requirement: list_wallets
`list_wallets()` SHALL вернуть живые неархивные кошельки и итог. У каждого
кошелька — `name`, `currency` (ISO-код валюты кошелька), `balance` на конец
сегодняшнего дня в валюте кошелька и `type` (`liquid` или `asset` — спека
`capital-and-debts`); у актива ещё `asset_type`. Долговые кошельки в списке не
показываются: их остатки — в `list_debts`. Итог `total` — это `total_eq`
wallet-report в `currency` по ликвидным кошелькам (активы и долги в него не
входят), с признаком `incomplete`, если курса нет хотя бы у одного такого
кошелька. Ответ несёт `total_scope: "liquid"` и подсказку `hint`: итог не равен
сумме всех показанных кошельков, для активов и долгов есть `net_worth`,
`list_assets` и `list_debts`. Источник — `GET /api/reports/accounts` и
`GET /api/reports/balance`.

#### Scenario: Что на карте
- **WHEN** модель вызывает `list_wallets`
- **THEN** у каждого кошелька есть `name`, `currency`, `balance`, `type`, и есть общий `total` в `currency`

#### Scenario: Актив и долг в списке
- **WHEN** у пользователя есть ликвидный кошелёк «Наличные», актив «Квартира» и долговой кошелёк «Заём Ивану»
- **THEN** в списке «Наличные» с `type: "liquid"` и «Квартира» с `type: "asset"` и `asset_type: "real_estate"`, «Займа Ивану» в списке нет, а `total_scope` — `"liquid"`

### Requirement: balance
`balance(wallet?, date?, currency?)` SHALL вернуть баланс на конец дня `date`
(по умолчанию — сегодня) из `GET /api/reports/balance`: по всем кошелькам, а
при заданном `wallet` — только по нему. Суммы даются в валюте кошелька, итог —
в `currency`. Строки кошельков и итог устроены как у `list_wallets`: `type`,
`asset_type`, `total_scope`; при заданном `wallet` итог — баланс этого кошелька
в `currency`, `total_scope` равен `"wallet"`, а `hint` в ответе нет.

#### Scenario: Баланс на дату
- **WHEN** `date: "2026-09-30"`, а 2026-09-30 была трата
- **THEN** трата учтена в балансе

#### Scenario: Один кошелёк-актив
- **WHEN** `wallet: "Квартира"`
- **THEN** в ответе один кошелёк с `type: "asset"`, а `total` — его баланс в `currency`

### Requirement: search_operations
`search_operations(from, to, text?, exclude_text?, categories?, wallets?, counterparty?, kind?, limit?, cursor?)`
SHALL вернуть до `limit` (1..50, по умолчанию 20) операций периода по
убыванию даты из `GET /api/reports/operations` с фильтрами wallet-report и
флаг `has_more`. Строка: дата, `kind`, сумма с валютой, категория, кошелёк
(или откуда/куда у перевода и долга), комментарий не длиннее 120 байт; у
операции `kind: "debt"` — ещё `counterparty`. `text` — массив вариантов
подстроки (1..10, каждый до 100 символов): подходит комментарий с ЛЮБЫМ из них;
варианты уходят повторённым `q`, операция под несколькими вариантами в
`total`/`count` входит один раз. `exclude_text` — массив вариантов подстроки
(1..10, каждый до 100 символов) с тем же сопоставлением, но обратным смыслом:
операция, чей комментарий содержит ЛЮБОЙ из вариантов, не попадает ни в
страницу, ни в `total`, `count` и `summary`; варианты уходят повторённым
`exclude_q`. Операция с пустым комментарием `exclude_text` не исключается.
Строка вместо массива в `text` или `exclude_text` — `-32602`. `counterparty` —
имя контрагента (правила имён — спека `capital-and-debts`): отбираются операции
по его долговым кошелькам (в wallet-report уходят их uuid как `wallet_uuid`);
у контрагента без долговых кошельков — пустой результат с `count: 0`.
`wallets` и `counterparty` вместе — `isError: true` с текстом «Задайте wallets
или counterparty, не оба.», wallet-report не вызывается.

#### Scenario: Поиск по комментарию
- **WHEN** `text: ["такси"]`, период — сентябрь
- **THEN** возвращаются только операции сентября с «такси» (или «Такси») в комментарии

#### Scenario: Синонимы одним вызовом
- **WHEN** `text: ["стриж", "парикмах", "barber", "haircut"]`
- **THEN** в wallet-report уходит один запрос с четырьмя `q`, в ответе операции с любым из слов

#### Scenario: Больше, чем лимит
- **WHEN** подходящих операций 70, `limit` не задан
- **THEN** возвращаются 20 последних, `has_more: true` и `next_cursor`

#### Scenario: Исключение ложного срабатывания
- **WHEN** `text: ["стриж"]`, `exclude_text: ["машинк"]`, в периоде есть «Стрижка» и «Машинка для стрижки волос»
- **THEN** в wallet-report уходят `q=стриж` и `exclude_q=машинк`, «Машинка для стрижки волос» нет ни в `operations`, ни в `total`, ни в `count`

#### Scenario: exclude_text без text
- **WHEN** `exclude_text: ["перевод"]`, `text` не задан
- **THEN** возвращаются все операции периода, кроме тех, где в комментарии есть «перевод»; `total` — по оставшимся

#### Scenario: exclude_text строкой
- **WHEN** `exclude_text: "машинка"`
- **THEN** ошибка JSON-RPC `-32602`, wallet-report не вызывается

#### Scenario: Слишком много вариантов исключения
- **WHEN** `exclude_text` содержит 11 вариантов
- **THEN** ошибка JSON-RPC `-32602`, wallet-report не вызывается

#### Scenario: Операции с контрагентом
- **WHEN** `counterparty: "Иван"`, `kind: "debt"`, у «Ивана» два долговых кошелька
- **THEN** в wallet-report уходят `kind=debt` и `wallet_uuid` обоих кошельков, строки несут `counterparty: "Иван"`

#### Scenario: Контрагент и кошельки
- **WHEN** `counterparty: "Иван"` и `wallets: ["Наличные"]`
- **THEN** `isError: true` с текстом «Задайте wallets или counterparty, не оба.», wallet-report не вызывается

#### Scenario: Контрагент без долговых кошельков
- **WHEN** контрагент «Анна» есть в справочнике, но долговых кошельков у неё нет
- **THEN** ответ с `count: 0` и пустым `operations`, без ошибки

### Requirement: Тип операций по умолчанию — расход
Аргумент `kind` у `search_operations` SHALL принимать `expense`, `income`,
`transfer`, `debt` или `any` и по умолчанию равняться `expense`: на вопрос
«сколько потратил» модель должна получить сумму расходов, а не сальдо.
`expense`, `income`, `transfer` и `debt` передаются в wallet-report как `kind`;
при `any` фильтр по типу не передаётся. Ответ эхом несёт фактический `kind`.
`debt` — прямая проводка кошелёк → кошелёк, у которой ровно одна сторона —
долговой кошелёк (выдача и возврат долга); прощение и проценты — это `expense`
и `income` по категории, а не `debt`. С `counterparty` и без явного `kind`
значение по умолчанию остаётся `expense`, а описание инструмента подсказывает
для долгов передавать `kind: "debt"`.

#### Scenario: Вопрос про траты без kind
- **WHEN** модель вызывает `search_operations(text: "такси")` без `kind`
- **THEN** в wallet-report уходит `kind=expense`, а в ответе `kind: "expense"`

#### Scenario: Все типы
- **WHEN** модель вызывает `search_operations(text: "Иван", kind: "any")`
- **THEN** в wallet-report фильтр `kind` не передаётся, в ответе `kind: "any"`

#### Scenario: Долги
- **WHEN** модель вызывает `search_operations(kind: "debt", counterparty: "Иван")`
- **THEN** в wallet-report уходит `kind=debt`, в ответе `kind: "debt"`

#### Scenario: Неизвестный тип
- **WHEN** `kind: "spending"`
- **THEN** ошибка JSON-RPC `-32602`, wallet-report не вызывается

### Requirement: Знак итога поиска
При `kind` `expense`, `income`, `transfer` или `debt` `total` SHALL быть
неотрицательным (для `debt` — сумма движения по долговым проводкам периода без
знака; направление смотрят по `from`/`to` строк и по `list_debts`). При
`kind: "any"` `total` SHALL быть сальдо — доходы минус расходы, прямые переводы
и долговые проводки не входят, — и описание инструмента говорит об этом явно.

#### Scenario: Расходы положительны
- **WHEN** `kind` не задан, найдены расходы на 1500
- **THEN** `total` — `"1500.00"`, а не `"-1500.00"`

#### Scenario: Сальдо по всем типам
- **WHEN** `kind: "any"`, `text: "Иван"`: расходы 3000 и доход 5000
- **THEN** `total` — `"2000.00"`, `kind: "any"`

#### Scenario: Долговые проводки
- **WHEN** `kind: "debt"`, `counterparty: "Иван"`: выдано 700 и возвращено 200
- **THEN** `total` неотрицательный и равен значению, которое отдал wallet-report для этого `kind`
