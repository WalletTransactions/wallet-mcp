# capital-and-debts Specification

## Purpose
TBD - created by archiving change add-capital-and-debt-tools. Update Purpose after archive.

## Requirements

### Requirement: Типы кошельков
Кошелёк леджера SHALL относиться ровно к одному из трёх типов: `liquid` —
обычный кошелёк (у него в справочнике счетов нет ни `asset_type`, ни
`counterparty_uuid`); `asset` — капитальный актив (`asset_type` не `null`);
долговой кошелёк (`counterparty_uuid` не `null`) — его остатки отдаёт только
`list_debts`, а в `list_wallets` и `balance` он не показывается. Тип `type` в
ответах `list_wallets` и `balance` — `liquid` или `asset`. Тип актива
(`asset_type`) в ответах — строка: `1` → `real_estate`, `2` → `vehicle`,
`3` → `other`.

#### Scenario: Квартира
- **WHEN** у кошелька «Квартира» в справочнике счетов `asset_type: 1`
- **THEN** в ответах он имеет `type: "asset"` и `asset_type: "real_estate"`

#### Scenario: Долговой кошелёк
- **WHEN** у кошелька «Заём Ивану» `counterparty_uuid` указывает на контрагента «Иван»
- **THEN** он не попадает в `list_wallets` и `balance`, а его остаток виден в `list_debts` у контрагента «Иван»

### Requirement: list_assets
`list_assets(from?, to?, currency?)` SHALL вернуть активы леджера из
`GET /api/reports/assets`: по каждому — `name`, `asset_type`, `currency`
(валюта актива), `is_archived`, `include_in_net_worth`, оценку `value` на конец
периода, вложено `invested`, переоценку `revaluation_total` (накопленную) и
`revaluation_period` (за период) и доходность `return_pct` (процент, один знак;
`null`, если вложено не больше нуля), а также те же суммы в валюте эквивалента
`value_eq`, `invested_eq`, `revaluation_total_eq`, `revaluation_period_eq`. В
ответе — объект `totals` с итогами `value_eq`, `invested_eq`,
`revaluation_total_eq`, `revaluation_period_eq` в `currency` и `incomplete`. Без `to` берётся сегодняшний
день в поясе `MCP_TZ`, без `from` — 1 января года `to`. Ответ несёт `period` и
`currency`. Суммы не пересчитываются сервисом: это значения wallet-report.

#### Scenario: Сколько стоит квартира
- **WHEN** модель вызывает `list_assets()` без аргументов
- **THEN** ответ содержит строку «Квартира» с `value`, `invested`, `return_pct`, итоги и `period` с `to` = сегодня

#### Scenario: Нет курса
- **WHEN** у актива в валюте без курса `value_eq` равен `null`
- **THEN** его строка в ответе есть, `value_eq` у неё `null`, а ответ несёт `incomplete: true`

#### Scenario: Активов нет
- **WHEN** у пользователя нет ни одного актива
- **THEN** `assets: []`, итоги нулевые, `isError` не выставляется

### Requirement: list_debts
`list_debts(from?, to?, counterparty?, include_zero?, currency?)` SHALL вернуть
долги из `GET /api/reports/debts`, сгруппированные по контрагентам: у
контрагента `name`, `is_archived`, нетто `balance_eq` и долговые кошельки; у
кошелька — `name`, `currency`, `is_archived`, `due_date` (срок возврата,
`null`, если не задан), `comment`, остаток на начало `balance_from`, `inflow`,
`outflow` и остаток на конец `balance_to` (в валюте кошелька) и `balance_to_eq`.
Каждому кошельку и контрагенту сервис SHALL добавить `direction`:
`owed_to_me` — остаток больше нуля (контрагент должен леджеру), `i_owe` —
меньше нуля, `settled` — ноль; по `balance_to` кошелька, по `balance_eq`
контрагента (контрагент без курса — `direction: null`). Итоги ответа —
`receivable_eq` («мне должны»), `payable_eq` («я должен», неотрицательное
число), `balance_eq` и `incomplete`. По умолчанию контрагенты и кошельки с
нулевым остатком на конец и без движения за период в ответ не попадают;
`include_zero: true` возвращает всех. Архивные контрагенты и кошельки с
ненулевым остатком показываются. `counterparty` — имя контрагента; с ним в
ответе только он. Период по умолчанию, `period` и `currency` — как у
`list_assets`.

#### Scenario: Кто мне должен
- **WHEN** модель вызывает `list_debts()`; Иван должен 500 EUR, леджер должен Петру 200 EUR
- **THEN** контрагент «Иван» с `direction: "owed_to_me"`, «Пётр» с `direction: "i_owe"`, итоги `receivable_eq: "500.00"`, `payable_eq: "200.00"`, `balance_eq: "300.00"`

#### Scenario: Один контрагент
- **WHEN** `counterparty: "иван"`
- **THEN** в ответе только контрагент «Иван» со всеми его кошельками, а итоги ответа — по нему

#### Scenario: Закрытый долг
- **WHEN** по кошельку «Заём Анне» остаток на конец периода нулевой и движения за период нет, `include_zero` не задан
- **THEN** контрагента «Анна» в ответе нет

#### Scenario: Срок возврата
- **WHEN** у долгового кошелька задан срок возврата 2026-12-31
- **THEN** у его строки `due_date: "2026-12-31"`

### Requirement: list_counterparties
`list_counterparties(include_archived?)` SHALL вернуть имена и признак
`is_archived` контрагентов леджера и `comment` из
`GET /api/reports/counterparties`. По умолчанию архивные не возвращаются.

#### Scenario: Справочник
- **WHEN** модель вызывает `list_counterparties()`; контрагенты «Иван» и архивный «Анна»
- **THEN** в списке только «Иван»

#### Scenario: С архивными
- **WHEN** `include_archived: true`
- **THEN** в списке «Иван» и «Анна», у «Анны» `is_archived: true`

### Requirement: net_worth
`net_worth(date?, currency?)` SHALL вернуть разбивку капитала на конец дня
`date` (по умолчанию — сегодня в поясе `MCP_TZ`) из итоговых полей
`GET /api/reports/balance`, в `currency`: `liquid` (ликвидные кошельки,
`total_eq`), `assets` (`capital_eq`), `net_worth` («всего с капиталом»,
`net_worth_eq`: ликвидные плюс активы с признаком `include_in_net_worth`),
`receivable` («мне должны», `receivable_eq`), `payable` («я должен»,
`payable_eq`), `with_debts` («итого с долгами», `with_debts_eq`) и признаки
неполноты `incomplete`, `assets_incomplete`, `debts_incomplete`. Суммы SHALL
быть значениями wallet-report без пересчёта в сервисе. Ответ несёт `date` и
`currency`, а описание инструмента объясняет, что `net_worth` не включает долги,
а `with_debts` включает.

#### Scenario: Сколько я стою
- **WHEN** `net_worth()`; ликвидные 1000.00, активы 90000.00, мне должны 500.00, я должен 200.00
- **THEN** `liquid: "1000.00"`, `assets: "90000.00"`, `receivable: "500.00"`, `payable: "200.00"`, а `net_worth` и `with_debts` — те, что отдал wallet-report

#### Scenario: Актив вне капитала
- **WHEN** у актива `include_in_net_worth: false`
- **THEN** он входит в `assets`, но не входит в `net_worth` — как у wallet-report

#### Scenario: Нет курса у долга
- **WHEN** у долгового кошелька нет курса к `currency`
- **THEN** `debts_incomplete: true`

### Requirement: net_worth_history
`net_worth_history(from, to, step, currency?)` SHALL вернуть динамику тех же
итогов по бакетам периода из `GET /api/reports/balance-series` без разбивки по
кошелькам: на бакет — `bucket_start`, `bucket_end`, `liquid`, `assets`,
`net_worth`, `receivable`, `payable`, `with_debts`, `incomplete`,
`assets_incomplete`, `debts_incomplete`; значения — на конец бакета.
`step` — `month` или `year`, иное значение — `-32602`. Больше 60 бакетов в
периоде — `isError: true` с текстом, что период надо сократить. Ответ несёт
`period`, `step` и `currency`; суммы — значения wallet-report.

#### Scenario: Динамика за год
- **WHEN** `from: "2026-01-01"`, `to: "2026-12-31"`, `step: "month"`
- **THEN** в ответе 12 бакетов в хронологическом порядке, у каждого `net_worth` на конец месяца

#### Scenario: Неверный шаг
- **WHEN** `step: "day"`
- **THEN** ошибка JSON-RPC `-32602`, wallet-report не вызывается

#### Scenario: Слишком длинный период
- **WHEN** `step: "month"`, период в 10 лет
- **THEN** `isError: true`, wallet-report не вызывается

### Requirement: Имена контрагентов
Аргумент `counterparty` SHALL принимать имя контрагента по тем же правилам, что
имена кошельков и категорий: без учёта регистра, `ё` = `е`, точное совпадение,
затем уникальный префикс; `"*"` — «все» (параметр снимается). Неоднозначное
имя — `isError: true` с текстом «"<имя>" подходит к нескольким: <имена через
запятую>. Уточните.», не найденное — «"<имя>" не найдено. Есть: <все имена
контрагентов через запятую>.». Архивные контрагенты участвуют в поиске имени.

#### Scenario: Префикс
- **WHEN** контрагенты «Иван» и «Игорь», `counterparty: "ива"`
- **THEN** выбирается «Иван»

#### Scenario: Все
- **WHEN** `counterparty: "*"`
- **THEN** фильтр не применяется, как будто аргумент не передан

#### Scenario: Не найден
- **WHEN** `counterparty: "Сергей"`, контрагентов «Иван» и «Анна»
- **THEN** `isError: true`, текст «"Сергей" не найдено. Есть: Иван, Анна.»

### Requirement: Недоступный отчёт капитала или долгов
Если wallet-report не ответил, ответил кодом, кроме `200` и `401`, или вернул
ответ без обязательных полей (например, старая версия без `/assets` или
итогов капитала в `/balance`), инструмент SHALL вернуть `isError: true` с
текстом «Отчёты временно недоступны, попробуйте позже.», без частичных данных.

#### Scenario: Старый wallet-report
- **WHEN** `GET /api/reports/assets` отвечает `404`
- **THEN** `list_assets` возвращает `isError: true` с этим текстом, остальные инструменты работают как прежде
