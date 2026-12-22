# wallet-tools Specification

## Purpose
Набор read-only инструментов кошелька для модели MCP-клиента: что каждый
инструмент принимает, откуда берёт данные в wallet-report и в каком виде их
возвращает, чтобы ответы на вопросы о тратах были посчитаны SQL, а не моделью.

## Requirements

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

### Requirement: Даты и период
Аргументы `from`, `to`, `compare_from`, `compare_to` и `date` SHALL быть датами
`ГГГГ-ММ-ДД`. Период включает оба дня целиком. Если дата не по формату или не
существует, а также если `from` позже `to`, инструмент возвращает
`isError: true` с текстом, какая дата неверна.

#### Scenario: Сентябрь
- **WHEN** `from: "2026-09-01"`, `to: "2026-09-30"`
- **THEN** в расчёт попадают операции с 2026-09-01 00:00 по 2026-09-30 23:59:59 включительно

#### Scenario: Перепутанные границы
- **WHEN** `from: "2026-09-30"`, `to: "2026-09-01"`
- **THEN** `isError: true`, wallet-report не вызывается

### Requirement: Валюта эквивалента
Инструменты с суммами SHALL принимать необязательный `currency` (ISO-код).
Если он не задан или пуст, используется первая подходящая из: `preferred_eq_currency`
справочника `GET /api/reports/currencies` (валюта, сохранённая пользователем);
`EUR`, если он есть в справочнике и не скрыт из эквивалента; валюта первого
кошелька из справочника `GET /api/reports/accounts`. Неизвестный код приводит к
`isError: true`. Если кошельков нет, возвращается `isError: true` с текстом
«Кошельков пока нет — заведите их в приложении.». Описание параметра SHALL
говорить модели, что он передаётся, только если пользователь сам назвал валюту,
и SHALL NOT содержать код валюты как пример.

#### Scenario: Описание параметра
- **WHEN** клиент запрашивает `tools/list`
- **THEN** в описании `currency` нет ни одного кода валюты и сказано, когда его передавать

#### Scenario: Валюта, выбранная пользователем
- **WHEN** справочник валют отвечает `preferred_eq_currency: "RUB"`, первый кошелёк — «Albanian» (ALL), `currency` не задан
- **THEN** суммы считаются в RUB, и в ответе `currency: "RUB"`

#### Scenario: Ничего не выбрано, EUR есть
- **WHEN** `preferred_eq_currency: null`, первый кошелёк — «Albanian» (ALL), `EUR` в справочнике есть и не скрыт
- **THEN** суммы считаются в EUR

#### Scenario: Валюта по умолчанию
- **WHEN** `preferred_eq_currency` нет, `EUR` в справочнике нет, у пользователя кошельки «Наличные» (RUB) и «Revolut» (USD) в этом порядке справочника, `currency` не задан
- **THEN** суммы считаются в RUB, и в ответе `currency: "RUB"`

#### Scenario: Явная валюта главнее
- **WHEN** `preferred_eq_currency: "RUB"`, вызов с `currency: "EUR"`
- **THEN** суммы считаются в EUR

### Requirement: Эхо условий расчёта
Каждый успешный ответ инструмента с суммами SHALL содержать `currency`, а
ответ инструмента с периодом — `period` `{"from","to"}` (и `compare_period`,
если он задан) в виде, в котором они ушли в расчёт.

#### Scenario: Проверка понимания «прошлого месяца»
- **WHEN** модель считает «прошлый месяц» за август и вызывает инструмент с `2026-08-01`..`2026-08-31`
- **THEN** ответ несёт `period: {"from":"2026-08-01","to":"2026-08-31"}`

### Requirement: Имена вместо идентификаторов
Аргументы с кошельками и категориями SHALL принимать имена. Имя сопоставляется
без учёта регистра (ASCII и кириллица), с `ё` = `е` и схлопнутыми пробелами:
сначала точное совпадение, затем уникальный префикс. Системные категории
(Transfer и т. п.) не участвуют. Если имя не нашлось и кончается пояснением
в скобках, оно сопоставляется ещё раз без пояснения; ошибки — с именем, как
его передали.

#### Scenario: Префикс
- **WHEN** категории «Продукты» и «Проезд», аргумент `"прод"`
- **THEN** выбирается «Продукты»

#### Scenario: Пояснение в скобках
- **WHEN** категория «Baby Sitter», аргумент `"Baby Sitter (Няня)"`
- **THEN** выбирается «Baby Sitter»

### Requirement: Неоднозначное и ненайденное имя
Если имя подходит к нескольким счетам, инструмент SHALL вернуть `isError: true`
с текстом «"<имя>" подходит к нескольким: <имена через запятую>. Уточните.».
Если не подходит ни к одному — `isError: true` с текстом «"<имя>" не найдено.
Есть: <все имена этого вида через запятую>.».

#### Scenario: Неоднозначность
- **WHEN** категории «Кафе» и «Кафе на работе», аргумент `"каф"`
- **THEN** `isError: true`, текст перечисляет «Кафе», «Кафе на работе», данные не возвращаются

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

### Requirement: list_categories
`list_categories()` SHALL вернуть имена живых неархивных категорий без
системных, в порядке справочника.

#### Scenario: Категории
- **WHEN** модель вызывает `list_categories`
- **THEN** в списке нет «Transfer» и архивных категорий

### Requirement: spending_by_category
`spending_by_category(from, to, categories?, compare_from?, compare_to?,
currency?)` SHALL вернуть расход по категориям за период из
`GET /api/reports/expense-structure`. Если `categories` заданы — только эти
строки и `total` по ним, иначе все категории и `total` периода.

#### Scenario: Няня и еда
- **WHEN** `from: "2026-09-01"`, `to: "2026-09-30"`, `categories: ["Няня","Продукты","Кафе"]`
- **THEN** ответ содержит три строки с суммами и `total`, равный их точной сумме

#### Scenario: Категория без трат
- **WHEN** выбранная категория существует, но в периоде по ней расходов нет
- **THEN** её строка присутствует с суммой `"0"`

### Requirement: Сравнение периодов в расходе
При заданных `compare_from` и `compare_to` `spending_by_category` SHALL
добавить к каждой строке `amount_before` и `delta` (`amount` − `amount_before`),
а к ответу — `total_before`. Задана только одна из границ — `isError: true`.

#### Scenario: Сентябрь против августа
- **WHEN** период сентябрь, период сравнения август, категория «Продукты»
- **THEN** строка несёт `amount`, `amount_before` и их разность `delta`

### Requirement: Итоги без потери точности
Суммы, которые складывает или вычитает сам сервис (`total` по выбранным
категориям, `delta`, `total_before`), SHALL считаться точной десятичной
арифметикой над строками wallet-report, без перевода в двоичную плавающую
точку. Если у какой-то слагаемой суммы нет курса, ответ несёт
`incomplete: true`.

#### Scenario: Копейки
- **WHEN** суммы категорий `"0.10"`, `"0.20"` и `"1999.99"`
- **THEN** `total` — `"2000.29"`

#### Scenario: Нет курса
- **WHEN** у одной из выбранных категорий `amount_eq` равен null
- **THEN** она не входит в `total`, а ответ несёт `incomplete: true`

### Requirement: income_expense_by_month
`income_expense_by_month(from, to, currency?)` SHALL вернуть по строке на
каждый календарный месяц периода (`month`, `income`, `expense`) из
`GET /api/reports/income-expense-by-month`, включая месяцы без операций, и
`incomplete`.

#### Scenario: Пустой месяц
- **WHEN** в июле не было операций
- **THEN** строка июля есть, с `income` и `expense`, равными нулю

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

### Requirement: Итог поиска от SQL
Если в wallet-report ушёл хотя бы один фильтр (всегда, кроме `kind: "any"`
без других фильтров), ответ `search_operations` SHALL содержать `total` —
сумму всех подходящих операций периода в `currency`, а не только показанных,
— и `incomplete` из `total_eq` и `total_incomplete` wallet-report.

#### Scenario: Сколько на такси
- **WHEN** 70 подходящих расходов, показано 20
- **THEN** `total` — сумма всех 70, посчитанная wallet-report

#### Scenario: Без фильтров
- **WHEN** `kind: "any"` и других фильтров нет
- **THEN** в ответе нет `total`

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

### Requirement: Недоступный wallet-report
Если wallet-report не ответил или ответил кодом, кроме `200` и `401`,
инструмент SHALL вернуть `isError: true` с текстом «Отчёты временно
недоступны, попробуйте позже.», без частичных данных.

#### Scenario: wallet-report остановлен
- **WHEN** модель вызывает `list_wallets`, а wallet-report недоступен
- **THEN** `isError: true` с этим текстом

### Requirement: spending_by_category_by_month
`spending_by_category_by_month(from, to, categories?, exclude_categories?,
months_of_year?, currency?)` SHALL вернуть расход по категориям из
`GET /api/reports/expense-by-category-by-month`: у строки — `category`,
`amount`, `count`, `avg_per_month`, а при заданных `categories` — `by_month`
(объект «`ГГГГ-ММ` → сумма» только с ненулевыми месяцами); в ответе —
`total`, `count`, `avg_per_month`, `months` и `incomplete`. Без `categories` —
все категории с расходом, без `by_month`.

#### Scenario: Алкоголь за два года
- **WHEN** `from: "2024-11-05"`, `to: "2026-11-04"`, `categories: ["Alcohol"]`, за период 37 покупок на 1304.09
- **THEN** строка «Alcohol» несёт `amount: "1304.09"`, `count: 37`, `months: "24.00"`, `avg_per_month: "54.34"`, а `total` равен `amount`

#### Scenario: Пустые месяцы не выводятся
- **WHEN** `categories: ["Bar"]`, по «Bar» в периоде расход только в июне и августе
- **THEN** `by_month` у «Bar» содержит ровно два ключа — июнь и август

#### Scenario: Все категории без помесячной разбивки
- **WHEN** не заданы ни `categories`, ни `exclude_categories`, ни `months_of_year`
- **THEN** у строк нет `by_month`, а `total` — итог всего расхода периода из wallet-report

### Requirement: Месяцы года
Аргумент `months_of_year` — список номеров месяцев 1..12 без повторов —
SHALL оставлять в расчёте только эти календарные месяцы периода: суммы,
`count`, `by_month` и делитель `months` считаются по ним. Ответ эхом несёт
`months_of_year` по возрастанию. Номер вне 1..12 или повтор — ошибка JSON-RPC
`-32602`.

#### Scenario: Лето против остальных
- **WHEN** период 2024-09-01..2026-08-31, `months_of_year: [6, 7, 8]`
- **THEN** в расчёт входят только июни, июли и августы 2025 и 2026 годов, `months: "6.00"`

#### Scenario: Остальные месяцы
- **WHEN** тот же период, `months_of_year: [1, 2, 3, 4, 5, 9, 10, 11, 12]`
- **THEN** `months: "18.00"`, и сумма `total` двух вызовов равна `total` вызова без `months_of_year`

#### Scenario: Выбранных месяцев нет в периоде
- **WHEN** период 2026-09-01..2026-10-31, `months_of_year: [6, 7, 8]`
- **THEN** `isError: true` с текстом «В периоде нет выбранных месяцев.», wallet-report не вызывается

#### Scenario: Тринадцатый месяц
- **WHEN** `months_of_year: [13]`
- **THEN** ошибка JSON-RPC `-32602`, wallet-report не вызывается

### Requirement: Длина помесячного периода
`spending_by_category_by_month` SHALL принимать период, задевающий не больше
36 календарных месяцев; длиннее — `isError: true` с текстом «Период — не
длиннее 36 месяцев. Разбейте его на части.», wallet-report не вызывается.

#### Scenario: Четыре года
- **WHEN** `from: "2022-01-01"`, `to: "2025-12-31"`
- **THEN** `isError: true` с этим текстом

### Requirement: Делитель среднего — доля месяцев по дням
`months` SHALL быть суммой по месяцам периода (а при `months_of_year` — только
выбранным) долей «дней месяца в периоде / дней в месяце», с двумя знаками
после точки. `avg_per_month` — сумма, делённая на `months`, точной десятичной
арифметикой, с округлением до precision валюты (половина — от нуля).

#### Scenario: Два года со сдвигом
- **WHEN** период 2024-11-05..2026-11-04
- **THEN** `months: "24.00"`: ноябрь 2024 даёт 26/30, ноябрь 2026 — 4/30, остальные месяцы по 1

#### Scenario: Полмесяца
- **WHEN** период 2026-09-01..2026-09-15, расход 300.00
- **THEN** `months: "0.50"`, `avg_per_month: "600.00"`

### Requirement: Исключение категорий
`spending_by_category`, `spending_by_category_by_month` и `search_operations`
SHALL принимать `exclude_categories` — имена категорий по тем же правилам
сопоставления, что `categories`, до 50: в расчёт идут все категории, кроме
них. С `categories` вместе — `isError: true` с текстом «Задайте categories
или exclude_categories, не оба.», wallet-report не вызывается.

#### Scenario: Всё, кроме ремонта
- **WHEN** `spending_by_category`, `exclude_categories: ["Ремонт", "Строй материал", "Мебель"]`
- **THEN** строки — все категории с расходом, кроме трёх, а `total` — точная сумма этих строк

#### Scenario: Поиск без категории
- **WHEN** `search_operations`, `exclude_categories: ["Ремонт"]`
- **THEN** в wallet-report уходит `exclude_category_uuid=<Ремонт>`, `total` — по всем расходам, кроме «Ремонта»

#### Scenario: Оба списка
- **WHEN** заданы `categories: ["Bar"]` и `exclude_categories: ["Alcohol"]`
- **THEN** `isError: true` с этим текстом

### Requirement: Число операций и среднее в spending_by_category
Строка `spending_by_category` SHALL нести `count` (из `op_count`
wallet-report) и `avg_per_month`, ответ — `months` и `avg_per_month` итога,
по правилу делителя выше. С периодом сравнения — также `count_before`,
`avg_per_month_before` у строк и `months_before`, `avg_per_month_before` в
ответе.

#### Scenario: Лето против девяти месяцев
- **WHEN** период 2026-06-01..2026-08-31, сравнение 2025-09-01..2026-05-31, `categories: ["Baby Sitter"]`, суммы 5733.00 и 27850.00
- **THEN** `months: "3.00"`, `months_before: "9.00"`, `avg_per_month: "1911.00"`, `avg_per_month_before: "3094.44"`

#### Scenario: Категория без трат
- **WHEN** выбранная категория существует, но в периоде по ней расходов нет
- **THEN** у строки `amount: "0"`, `count: 0`, `avg_per_month` — ноль с precision валюты

### Requirement: Страницы search_operations
При `has_more: true` ответ `search_operations` SHALL содержать `next_cursor`
— строку из `next_cursor_date` и `next_cursor_uuid` wallet-report через `|`.
Аргумент `cursor` с этим значением SHALL запрашивать следующую страницу
(`cursor_date`/`cursor_uuid` wallet-report); `total` и `count` — те же, что
на первой странице. При `has_more: false` поля `next_cursor` нет.

#### Scenario: Вторая страница
- **WHEN** первый вызов вернул `has_more: true` и `next_cursor`, второй вызов — те же аргументы и `cursor: <next_cursor>`
- **THEN** второй ответ — следующие операции, `total` и `count` как в первом

#### Scenario: Последняя страница
- **WHEN** подходящих операций меньше `limit`
- **THEN** `has_more: false`, `next_cursor` нет

### Requirement: Неверный курсор
`cursor` не той формы SHALL давать `isError: true` с текстом
`cursor неверен: передайте next_cursor из прошлого ответа без изменений.` до
обращения к wallet-report. `has_more: true` без курсора в ответе
wallet-report SHALL давать «Отчёты временно недоступны, попробуйте позже.»

#### Scenario: Курсор без страницы от wallet-report
- **WHEN** wallet-report ответил `has_more: true` без `next_cursor_date`/`next_cursor_uuid`
- **THEN** «Отчёты временно недоступны, попробуйте позже.»

#### Scenario: Испорченный курсор
- **WHEN** `cursor: "abc"`
- **THEN** `isError: true`, `cursor неверен: передайте next_cursor из прошлого ответа без изменений.`, запроса к wallet-report нет

### Requirement: Период search_operations по умолчанию
`from` и `to` у `search_operations` SHALL быть необязательными: без `to`
период заканчивается сегодня в поясе `MCP_TZ`, без `from` — начинается с
начала истории. Если `from` не задан, в ответе `period.from` SHALL быть
`null`, `period.to` — фактическая дата конца. Остальные инструменты с
периодом по-прежнему требуют `from` и `to`.

#### Scenario: Когда последний раз
- **WHEN** сегодня 2026-11-06, вызов `search_operations(text: ["стриж"])` без `from` и `to`
- **THEN** поиск идёт по всей истории по 2026-11-06 включительно, `period: {"from": null, "to": "2026-11-06"}`

#### Scenario: Только начало
- **WHEN** сегодня 2026-11-06, `from: "2026-01-01"` без `to`
- **THEN** `period: {"from": "2026-01-01", "to": "2026-11-06"}`

#### Scenario: Начало в будущем
- **WHEN** сегодня 2026-11-06, `from: "2026-12-01"` без `to`
- **THEN** `isError: true`, `Период неверен: from (2026-12-01) позже to (2026-11-06).`, wallet-report не вызывается

### Requirement: Сводка поиска
Если ответ `search_operations` содержит `total` (то есть в wallet-report ушёл
хотя бы один фильтр), он SHALL содержать `summary` — сводку по ВСЕМ подходящим
операциям периода, а не только по показанным: `first_date` и `last_date`
(ГГГГ-ММ-ДД самой ранней и самой поздней подходящей операции), `by_category` —
массив `{category, count, total}` по убыванию `total` (не более 20 строк; если
категорий больше, добавляется `by_category_truncated: true`), `total` в `currency`
ответа, и `avg_interval_days` — среднее число дней между соседними по дате
подходящими операциями, `(last_date − first_date) / (count − 1)` с одним знаком
после запятой. Даты, `by_category` и `total` в `by_category` берутся из ответа
wallet-report; `avg_interval_days` — единственное значение, которое сервис
вычисляет сам, и только по датам, не по суммам. При `count` меньше 2
`avg_interval_days` SHALL отсутствовать; при `count` равном 0 — `summary`
SHALL быть без `first_date`, `last_date` и `avg_interval_days`, с пустым
`by_category`. Без фильтров (`kind: "any"` и ничего больше) `summary` нет.

#### Scenario: Когда последний раз и сколько в среднем между
- **WHEN** `text: ["стриж"]`, 3 подходящие операции, самая ранняя 2026-03-04, самая поздняя 2026-11-06 (247 дней между ними)
- **THEN** `summary.first_date` — `"2026-03-04"`, `summary.last_date` — `"2026-11-06"`, `summary.avg_interval_days` — `"123.5"`

#### Scenario: Сводка шире страницы
- **WHEN** подходящих операций 70, показано 20, самая ранняя вне страницы
- **THEN** `summary.first_date` — дата самой ранней из всех 70

#### Scenario: Разбивка по категориям
- **WHEN** подходящие операции лежат в «Personal Care» (2 шт.) и «Красота и уход» (1 шт.)
- **THEN** `summary.by_category` содержит обе категории с `count` и `total`, посчитанными wallet-report

#### Scenario: Одна операция
- **WHEN** найдена ровно одна подходящая операция
- **THEN** в `summary` есть `first_date` и `last_date` (одинаковые), `avg_interval_days` нет

#### Scenario: Ничего не найдено
- **WHEN** подходящих операций нет
- **THEN** `count: 0`, `summary.by_category` — пустой массив, `first_date`, `last_date` и `avg_interval_days` нет

#### Scenario: Без фильтров
- **WHEN** `kind: "any"` и других фильтров нет
- **THEN** в ответе нет ни `total`, ни `summary`

### Requirement: Совпадения вне фильтра категорий
Если в `search_operations` заданы и `text`, и `categories`, ответ SHALL
содержать `other_matches` — массив `{category, count, total}` по категориям,
которых нет в `categories`, где комментарий операций периода тоже совпал с
`text` (с учётом `exclude_text`, `wallets` и `kind`). Значения считает
wallet-report. Если таких категорий нет, `other_matches` SHALL быть пустым
массивом, а не отсутствовать: пустой массив — «проверено, ничего нет».
Без `text` или без `categories` `other_matches` в ответе нет.

#### Scenario: Стрижка записана в другой категории
- **WHEN** `text: ["стриж"]`, `categories: ["Personal Care"]`, ещё одна «Стрижка» 15 € лежит в «Красота и уход»
- **THEN** `other_matches` — `[{"category": "Красота и уход", "count": 1, "total": "15.00"}]`, а `total` и `summary` относятся только к «Personal Care»

#### Scenario: Вне фильтра ничего нет
- **WHEN** `text: ["стриж"]`, `categories: ["Personal Care"]`, других категорий с совпадением нет
- **THEN** `other_matches` — `[]`

#### Scenario: Без categories
- **WHEN** `text: ["стриж"]`, `categories` не задан
- **THEN** в ответе нет `other_matches`, разбивку по категориям модель берёт из `summary.by_category`

### Requirement: Устаревший wallet-report без сводки
Если wallet-report не вернул `summary` или `other_matches`, на которые сервис
рассчитывал (старая версия), `search_operations` SHALL ответить как раньше —
страница, `total`, `count`, `incomplete` — без `summary` и `other_matches`, а не
`isError`.

#### Scenario: Старый wallet-report
- **WHEN** wallet-report отвечает `200` без `summary`
- **THEN** ответ содержит `operations` и `total`, но не содержит `summary`, ошибки нет

### Requirement: ledger_overview
`ledger_overview()` без аргументов SHALL вернуть, что есть в леджере и какое
сегодня число, чтобы модель не просила период у пользователя. Ответ содержит:
`today` (`ГГГГ-ММ-ДД` в поясе сервиса), `weekday` (по-русски, строчными),
`data_period` `{"from","to"}` — от даты первой операции до сегодня, но не длиннее
36 месяцев (при более длинной истории `from` сдвигается так, что период
укладывается в 36 месяцев и начинается с первого числа месяца), `operations_count`
(число живых операций за всё время), `wallets` (`name`, `currency` живых
неархивных кошельков в порядке справочника), `currencies` (ISO-коды без повторов),
`default_currency` (валюта по умолчанию из «Валюта эквивалента») и `hint`.
Источники — `GET /api/reports/data-range`, `GET /api/reports/accounts` и
`GET /api/reports/currencies` wallet-report; сервис
сам операций не читает и ничего не суммирует.

Если операций нет, `data_period` равен `null`, `operations_count` — `0`, а `hint`
— «Операций пока нет — заведите их в приложении.». Иначе `hint` — «Если
пользователь не назвал период, бери data_period. Суммы и средние бери из
инструментов, сам не считай.».

#### Scenario: Данные за год
- **WHEN** первая операция 2025-12-01, сегодня 2026-11-19, 475 операций, один кошелёк «Карта Visa» в EUR
- **THEN** `data_period` — `{"from":"2025-12-01","to":"2026-11-19"}`, `operations_count` — `475`, `default_currency` — `EUR`, `hint` содержит «бери data_period»

#### Scenario: Длинная история
- **WHEN** первая операция 2019-03-14, сегодня 2026-11-19
- **THEN** `data_period.from` — `2023-12-01`, `data_period.to` — `2026-11-19`, период не длиннее 36 месяцев

#### Scenario: Пустой леджер
- **WHEN** в леджере нет операций
- **THEN** `data_period` — `null`, `operations_count` — `0`, `hint` — «Операций пока нет — заведите их в приложении.», `isError` не выставляется

#### Scenario: Нет доступа к данным
- **WHEN** wallet-report не отвечает или возвращает ошибку
- **THEN** `isError: true` с текстом ошибки, как у остальных инструментов

#### Scenario: Выбранная валюта в обзоре
- **WHEN** справочник валют отвечает `preferred_eq_currency: "EUR"`, первый кошелёк — «Albanian» (ALL)
- **THEN** `default_currency` — `EUR`

### Requirement: Подсказка про период в описаниях
Описание каждого инструмента с периодом (`spending_by_category`,
`spending_by_category_by_month`, `income_expense_by_month`, `search_operations`)
SHALL начинаться с фразы «Период не назван — сначала вызови ledger_overview.».
Описание `ledger_overview` SHALL начинаться с фразы «Вызови первым, если период
в вопросе не назван.».

#### Scenario: Описание инструмента с периодом
- **WHEN** клиент вызывает `tools/list`
- **THEN** `description` у `spending_by_category_by_month` начинается с «Период не назван — сначала вызови ledger_overview.»

#### Scenario: Описание ledger_overview
- **WHEN** клиент вызывает `tools/list`
- **THEN** `description` у `ledger_overview` начинается с «Вызови первым, если период в вопросе не назван.»

### Requirement: Похожие категории при нулевом расходе
Если в `spending_by_category` или `spending_by_category_by_month` заданы
`categories` и у выбранной категории нет расхода (`amount` `"0"`), её строка
SHALL содержать `similar` — массив `{category, amount, count}` по похожим
категориям с расходом; значения берутся из wallet-report. Если таких нет,
`similar` SHALL быть `[]`, а не отсутствовать: «проверено, ничего нет». У
строк с расходом и без `categories` поля `similar` нет.

#### Scenario: Кафе записано в англоязычные категории
- **WHEN** `categories: ["Кафе и рестораны"]`, по ней за период расхода нет, а «Café» (14 операций, 112.44) и «Restaurants» (64 операции, 987.39) расход имеют
- **THEN** строка «Кафе и рестораны» несёт `amount: "0"` и `similar`, где «Restaurants» (`987.39`, `64`) идёт перед «Café» (`112.44`, `14`)

#### Scenario: Тема есть, расхода у похожих нет
- **WHEN** `categories: ["Кафе"]`, по «Кафе» расхода нет, а «Restaurants» тоже без расхода за период
- **THEN** строка «Кафе» несёт `similar: []`

#### Scenario: Тема категории не определена
- **WHEN** `categories: ["Няня"]`, по ней расхода нет
- **THEN** строка «Няня» несёт `similar: []`

#### Scenario: Расход есть
- **WHEN** `categories: ["Café"]`, по «Café» за период есть расход
- **THEN** у строки «Café» нет поля `similar`

#### Scenario: Похожая категория уже выбрана
- **WHEN** `categories: ["Кафе и рестораны", "Café"]`, по «Кафе и рестораны» расхода нет, по «Café» есть
- **THEN** `similar` у «Кафе и рестораны» не содержит «Café»

#### Scenario: Без categories
- **WHEN** `categories` не задан
- **THEN** ни у одной строки нет `similar`

#### Scenario: wallet-report без op_count
- **WHEN** wallet-report не возвращает `op_count`, у выбранной категории `amount` `"0"`
- **THEN** `similar` строится по суммам, у элементов `count` равен `null`, ошибки нет

### Requirement: Какие категории считаются похожими
В `similar` SHALL попадать категория, только если она той же темы, что
выбранная, её расход в периоде не нулевой (с `months_of_year` — за выбранные
месяцы) и её нет в `categories` и `exclude_categories`. Тему задаёт
встроенный список групп слов на русском и английском (кафе и рестораны,
продукты и т. п.): регистр не важен, `ё` = `е`, `é` = `e`, короткое слово
«кафе» совпадает целиком. Не больше пяти категорий, по убыванию расхода.

#### Scenario: Не больше пяти
- **WHEN** у выбранной нулевой категории семь категорий той же темы с расходом
- **THEN** в `similar` пять с наибольшим расходом

#### Scenario: Слово, лишь начинающееся как тема
- **WHEN** выбранная нулевая категория «Кафе», а расход есть в «Кафель»
- **THEN** «Кафель» в `similar` нет

#### Scenario: Регистр и диакритика
- **WHEN** выбранная нулевая категория «КАФЕ», расход есть в «Café»
- **THEN** «Café» есть в `similar`

#### Scenario: Помесячный инструмент и месяцы года
- **WHEN** `spending_by_category_by_month`, `categories: ["Кафе и рестораны"]`, `months_of_year: [6, 7, 8]`, а «Café» тратили только зимой
- **THEN** `similar` у «Кафе и рестораны» не содержит «Café»

### Requirement: "*" означает все
Если в `wallets`, `categories` или `exclude_categories` среди имён есть `"*"`
или `wallet` равен `"*"`, инструмент SHALL отвечать так, как будто этот
параметр не передан: без фильтра и без ошибки «не найдено». Другие имена в том
же массиве при этом не учитываются. Описания `wallets` и `categories` в
`tools/list` SHALL говорить, что для выбора всех параметр не передаётся.

#### Scenario: Все кошельки в поиске
- **WHEN** `search_operations` с `categories: ["Baby Sitter"]`, `wallets: ["*"]`
- **THEN** запрос в wallet-report уходит без `wallet_uuid`, ответ — операции «Baby Sitter» из всех кошельков, `isError` нет

#### Scenario: Все категории в расходе
- **WHEN** `spending_by_category` с `categories: ["*"]`
- **THEN** ответ такой же, как без `categories`: все категории периода и `total` из `total_eq`

#### Scenario: Звёздочка вместе с именем
- **WHEN** `wallets: ["*", "Cash"]`
- **THEN** фильтра по кошелькам нет

#### Scenario: Баланс по всем
- **WHEN** `balance` с `wallet: "*"`
- **THEN** ответ как без `wallet`: все кошельки и `total`

### Requirement: Совпадения вне фильтра кошельков
Если в `search_operations` задан `wallets`, курсора нет и подходящих операций
нет (`count` 0), ответ SHALL содержать `outside_wallets: {count, total}` по тем
же условиям во всех кошельках; значения считает wallet-report. `count: 0` —
«проверено, нет и в других кошельках». В остальных случаях поля нет.

#### Scenario: Операции лежат в другом кошельке
- **WHEN** `categories: ["Baby Sitter"]`, `wallets` — все кошельки, кроме Cash, а все 7 операций периода сделаны с Cash на 2 078.00
- **THEN** `count` 0, `operations` пуст, `outside_wallets` — `{"count": 7, "total": "2078.00"}`

#### Scenario: Нигде нет
- **WHEN** `categories: ["Baby Sitter"]`, `wallets: ["Cash"]`, операций по категории в периоде нет ни в одном кошельке
- **THEN** `outside_wallets` — `{"count": 0, "total": "0.00"}`

#### Scenario: Нашлось
- **WHEN** `wallets: ["Cash"]`, найдено 3 операции
- **THEN** поля `outside_wallets` нет, второй запрос не делается

#### Scenario: Без wallets
- **WHEN** `categories: ["Baby Sitter"]` без `wallets`, ничего не найдено
- **THEN** поля `outside_wallets` нет

#### Scenario: Второй запрос не удался
- **WHEN** `wallets: ["Cash"]`, ничего не найдено, а повторный запрос без кошельков wallet-report отклонил или вернул без итога
- **THEN** основной ответ возвращается без ошибки и без `outside_wallets`

#### Scenario: Следующая страница
- **WHEN** `wallets: ["Cash"]` и передан `cursor`
- **THEN** поля `outside_wallets` нет, второй запрос не делается
