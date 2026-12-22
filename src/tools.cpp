#include "tools.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "category_themes.hpp"
#include "clients/reports_client.hpp"
#include "decimal.hpp"
#include "expense/text.hpp"
#include "util/log.hpp"

using nlohmann::json;
using ojson = nlohmann::ordered_json;

namespace tools {

const char* const kReportsUnavailable = "Отчёты временно недоступны, попробуйте позже.";
const char* const kNoWallets = "Кошельков пока нет — заведите их в приложении.";
const char* const kDocsUnavailable = "Справка временно недоступна, попробуйте позже.";
const char* const kDocsForbidden = "Справка недоступна для этого токена.";
const char* const kDocsEmptyQuestion = "Вопрос пустой.";

const char* to_string(Outcome::Kind k) {
    switch (k) {
    case Outcome::Kind::Ok:
        return "ok";
    case Outcome::Kind::ToolError:
        return "tool_error";
    case Outcome::Kind::Unavailable:
        return "unavailable";
    }
    return "ok";
}

namespace {

// ---------------------------------------------------------------------------
// Схемы. Описания — на русском: их читает модель клиента.

constexpr int kMaxNames = 50;     // столько uuid wallet-report принимает в фильтре
constexpr const char* kAllNames = "*"; // «все» в wallets/categories/exclude_categories/wallet
constexpr int kMaxTextChars = 100; // q у /operations
constexpr int kMaxTextVariants = 10; // повторов q у /operations
constexpr int kMaxCursorChars = 80;  // «дата|uuid»: 26 + 1 + 36 с запасом
constexpr int kDefaultLimit = 20;
constexpr std::size_t kCommentBytes = 120;
constexpr int kMaxQuestionChars = 1000; // как maxLength в openapi.yaml wallet-docs

// Начала описаний (change add-ledger-overview-tool): описания доходят до модели в
// любом клиенте, в отличие от instructions, и стоят там, где модель решает, чем
// заполнить from/to. Тесты сверяют начало каждого description.
constexpr const char* kPeriodFirst = "Период не назван — сначала вызови ledger_overview.";
constexpr const char* kOverviewFirst = "Вызови первым, если период в вопросе не назван.";

json date_prop(const std::string& description) {
    return {{"type", "string"}, {"format", "date"}, {"description", description}};
}

json names_prop(const std::string& description) {
    return {{"type", "array"},
            {"items", {{"type", "string"}}},
            {"minItems", 1},
            {"maxItems", kMaxNames},
            {"description", description}};
}

json currency_prop() {
    return {{"type", "string"},
            {"description", "ISO-код валюты эквивалента для сумм. Передавай, только если пользователь сам назвал валюту "
                            "в вопросе; иначе не передавай — сервер возьмёт валюту из настроек пользователя; "
                            "фактическая валюта всегда есть в ответе (currency)"}};
}

json tool(const std::string& name, const std::string& description, json properties,
          std::vector<std::string> required = {}) {
    json schema = {{"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
    if (!required.empty()) schema["required"] = required;
    return {{"name", name}, {"description", description}, {"inputSchema", std::move(schema)}};
}

json build_registry() {
    json from = date_prop("Начало периода, ГГГГ-ММ-ДД, день включается");
    json to = date_prop("Конец периода, ГГГГ-ММ-ДД, день включается");
    json tools = json::array();
    tools.push_back(tool("ledger_overview",
                         std::string(kOverviewFirst) +
                             " Что есть в леджере: сегодняшняя дата и день недели (today, weekday), период данных "
                             "data_period (от первой операции до сегодня, не длиннее 36 месяцев), число операций "
                             "operations_count, кошельки wallets, валюты currencies и валюта по умолчанию "
                             "default_currency. Бери период из data_period и не спрашивай его у пользователя.",
                         json::object()));
    tools.push_back(tool("list_wallets",
                         "Кошельки пользователя (без архивных и долговых): имя, валюта, баланс на конец сегодняшнего дня "
                         "в валюте кошелька и type — liquid или asset (актив: квартира, авто). Итог total (посчитан "
                         "сервером) — только ликвидные кошельки, он не равен сумме всех показанных; активы — "
                         "list_assets, долги — list_debts, всё вместе — net_worth.",
                         {{"currency", currency_prop()}}));
    tools.push_back(tool("list_categories",
                         "Имена категорий пользователя (без системных и архивных) — точные имена для аргументов "
                         "categories других инструментов.",
                         json::object()));
    json exclude = names_prop("Имена категорий, которые не учитывать: в расчёт идут все остальные. Не вместе с "
                              "categories");
    tools.push_back(tool(
        "spending_by_category",
        std::string(kPeriodFirst) +
            " Итоги расхода по категориям за период: сумма каждой категории (amount), число операций (count) и "
        "среднее в месяц (avg_per_month), итог total — их сумма, посчитанная сервером, и months — сколько месяцев "
        "в периоде (делитель среднего). categories — имена категорий (можно начало имени); без них — все "
        "категории с расходом за период и total всего расхода; exclude_categories — все, кроме этих. С "
        "compare_from и compare_to — то же за период сравнения: amount_before, delta = amount − amount_before, "
        "total_before, count_before, avg_per_month_before и months_before; периоды разной длины сравнивай по "
        "avg_per_month. Если у выбранной категории amount 0, смотри similar — расход той же темы лежит в других "
        "категориях (имя, amount, count).",
        {{"from", from},
         {"to", to},
         {"categories", names_prop("Имена категорий, например [\"Няня\", \"Продукты\"]. Нужны все — не передавай")},
         {"exclude_categories", exclude},
         {"compare_from", date_prop("Начало периода сравнения, ГГГГ-ММ-ДД — только вместе с compare_to")},
         {"compare_to", date_prop("Конец периода сравнения, ГГГГ-ММ-ДД, включительно — только вместе с compare_from")},
         {"currency", currency_prop()}},
        {"from", "to"}));
    tools.push_back(tool(
        "spending_by_category_by_month",
        std::string(kPeriodFirst) +
            " Средние в месяц, расход по месяцам и сезонность по категориям. У каждой категории сумма за период "
        "(amount), число операций (count) и среднее в месяц (avg_per_month); в ответе итог total, count, months — "
        "сколько месяцев в расчёте (неполные месяцы — по доле дней) и avg_per_month итога, всё посчитано "
        "сервером. С categories у строк есть by_month — суммы по непустым месяцам «ГГГГ-ММ». Период from..to — "
        "непрерывный, не длиннее 36 месяцев; months_of_year — фильтр месяцев года внутри периода: лето — [6, 7, "
        "8], остальные месяцы — вторым вызовом с тем же периодом. Если у выбранной категории amount 0, смотри "
        "similar — расход той же темы лежит в других категориях (имя, amount, count).",
        {{"from", from},
         {"to", to},
         {"categories", names_prop("Имена категорий; с ними в ответе есть by_month. Нужны все — не передавай")},
         {"exclude_categories", exclude},
         {"months_of_year", {{"type", "array"},
                             {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 12}}},
                             {"minItems", 1},
                             {"maxItems", 12},
                             {"uniqueItems", true},
                             {"description", "Номера месяцев года 1..12 без повторов, например [6, 7, 8] — только "
                                             "июни, июли и августы периода"}}},
         {"currency", currency_prop()}},
        {"from", "to"}));
    tools.push_back(tool("income_expense_by_month",
                         std::string(kPeriodFirst) +
                             " Доход (income) и расход (expense) по каждому календарному месяцу периода, включая "
                             "месяцы без операций (с нулями).",
                         {{"from", from}, {"to", to}, {"currency", currency_prop()}}, {"from", "to"}));
    tools.push_back(tool("balance",
                         "Баланс на конец дня date (по умолчанию — сегодня): по всем кошелькам или только по "
                         "кошельку wallet. Баланс кошелька — в его валюте, итог total — в валюте currency; без wallet "
                         "это только ликвидные кошельки (total_scope), активы и долги в него не входят — смотри "
                         "net_worth.",
                         {{"wallet", {{"type", "string"}, {"description", "Имя кошелька (можно начало имени)"}}},
                          {"date", date_prop("День, ГГГГ-ММ-ДД: баланс на его конец")},
                          {"currency", currency_prop()}}));
    tools.push_back(tool(
        "search_operations",
        std::string(kPeriodFirst) +
            " Поиск операций за период по комментарию (text), категориям (categories или все, кроме "
        "exclude_categories), кошелькам и типу kind. text — список вариантов: подходит комментарий с ЛЮБЫМ из "
        "них, поэтому синонимы и переводы передавай одним вызовом, например [\"стриж\", \"парикмах\", "
        "\"barber\", \"haircut\"]. Возвращает до limit последних операций; has_more: true — есть более ранние, "
        "тогда в ответе next_cursor: передай его в cursor с теми же остальными аргументами, чтобы получить "
        "следующую страницу. exclude_text — обратный фильтр: операции, где комментарий содержит ЛЮБОЙ из "
        "вариантов, не попадают ни в список, ни в total, ни в summary; им отсекай ложные срабатывания, "
        "например text [\"стриж\"] и exclude_text [\"машинк\"]. total — сумма ВСЕХ подходящих операций периода, "
        "посчитанная сервером, и count — их число, одни и те же на любой странице. summary — тоже по всем "
        "подходящим операциям, а не по странице: first_date и last_date (первая и последняя операция), "
        "avg_interval_days (среднее число дней между соседними, при count от 2) и by_category — категории с "
        "count и total. other_matches (при text и categories) — категории ВНЕ categories, где комментарий тоже "
        "совпал с text; если он не пуст, скажи пользователю, что такие операции есть в других категориях. "
        "Нужны все кошельки — не передавай wallets. outside_wallets (при wallets, когда ничего не нашлось) — "
        "count и total таких же операций во всех кошельках; если count больше 0, повтори поиск без wallets, "
        "а не отвечай, что операций нет. "
        "kind по умолчанию \"expense\": total — сколько потрачено, "
        "неотрицательное. kind \"income\" и \"transfer\" — сумма доходов или переводов. kind \"debt\" — выдача и "
        "возврат долга (прямая проводка с долговым кошельком), total — сумма движения без знака; для долгов "
        "передавай kind \"debt\" и counterparty — имя контрагента (не вместе с wallets), остаток долга — в "
        "list_debts. kind \"any\" — все "
        "типы, тогда total — сальдо: доходы минус расходы, прямые переводы и долги в него не входят; "
        "при \"any\" без других фильтров total нет. Период необязателен: без to — по сегодня, без from — с "
        "начала истории (в ответе period.from: null). Для вопросов «когда последний раз…», «когда впервые…» "
        "период не задавай.",
        {{"from", date_prop("Начало периода, ГГГГ-ММ-ДД, день включается. Не задан — с начала истории")},
         {"to", date_prop("Конец периода, ГГГГ-ММ-ДД, день включается. Не задан — сегодня")},
         {"text", {{"type", "array"},
                   {"items", {{"type", "string"}, {"maxLength", kMaxTextChars}}},
                   {"minItems", 1},
                   {"maxItems", kMaxTextVariants},
                   {"description", "Варианты подстроки комментария (до 10, каждый до 100 символов), без учёта "
                                   "регистра; подходит комментарий с любым из них"}}},
         {"exclude_text", {{"type", "array"},
                           {"items", {{"type", "string"}, {"maxLength", kMaxTextChars}}},
                           {"minItems", 1},
                           {"maxItems", kMaxTextVariants},
                           {"description", "Исключить операции: варианты подстроки комментария (до 10, каждый до "
                                           "100 символов), без учёта регистра; операция, где комментарий "
                                           "содержит любой из них, не попадает в ответ"}}},
         {"categories", names_prop("Имена категорий. Нужны все — не передавай")},
         {"exclude_categories", exclude},
         {"wallets", names_prop("Имена кошельков. Нужны все — не передавай")},
         {"counterparty", {{"type", "string"},
                           {"description", "Имя контрагента (можно начало имени): операции по его долговым "
                                           "кошелькам; с kind \"debt\". Не вместе с wallets"}}},
         {"kind", {{"type", "string"},
                   {"enum", {"expense", "income", "transfer", "debt", "any"}},
                   {"description", "Тип операций, по умолчанию expense"}}},
         {"limit", {{"type", "integer"},
                    {"minimum", 1},
                    {"maximum", 50},
                    {"description", "Сколько операций показать, 1..50, по умолчанию 20"}}},
         {"cursor", {{"type", "string"},
                     {"maxLength", kMaxCursorChars},
                     {"description", "next_cursor из прошлого ответа — следующая страница. Передавай без "
                                     "изменений, остальные аргументы — те же"}}},
         {"currency", currency_prop()}}));
    constexpr const char* kPeriodDefault =
        " Период необязателен: без to — сегодня, без from — с 1 января года to.";
    tools.push_back(tool(
        "list_assets",
        "Капитал: активы (квартира, авто, прочее) — оценка value, вложено invested, переоценка (revaluation_total "
        "накопленная, revaluation_period за период), доходность return_pct в процентах и те же суммы в валюте "
        "currency (*_eq); totals — итоги по активам." +
            std::string(kPeriodDefault),
        {{"from", date_prop("Начало периода, ГГГГ-ММ-ДД (для переоценки за период)")},
         {"to", date_prop("Дата оценки, ГГГГ-ММ-ДД, включительно")},
         {"currency", currency_prop()}}));
    tools.push_back(tool(
        "list_debts",
        "Долги и займы по контрагентам: остаток на конец периода balance_to (direction: owed_to_me — мне должны, "
        "i_owe — я должен, settled — закрыт), срок возврата due_date, движение за период inflow и outflow. "
        "receivable_eq — сколько мне должны, payable_eq — сколько должен я, balance_eq — разница. counterparty — "
        "только один контрагент; закрытые долги без движения скрыты, include_zero показывает их. Только долги: "
        "общий итог «сколько я стою с долгами» — в net_worth." +
            std::string(kPeriodDefault),
        {{"from", date_prop("Начало периода, ГГГГ-ММ-ДД (для движения inflow и outflow)")},
         {"to", date_prop("Конец периода (дата остатка), ГГГГ-ММ-ДД, включительно")},
         {"counterparty", {{"type", "string"}, {"description", "Имя контрагента (можно начало имени). Все — не передавай"}}},
         {"include_zero", {{"type", "boolean"}, {"description", "true — показать и закрытые долги без движения"}}},
         {"currency", currency_prop()}}));
    tools.push_back(tool("list_counterparties",
                         "Контрагенты, у которых могут быть долги: точные имена для counterparty в list_debts и "
                         "search_operations.",
                         {{"include_archived", {{"type", "boolean"}, {"description", "true — и архивные"}}}}));
    tools.push_back(tool(
        "net_worth",
        "Сколько я стою: капитал, «мои деньги», «сколько у меня всего», «сколько я стою с долгами». На конец дня "
        "date (по умолчанию сегодня) liquid — ликвидные кошельки, assets — активы, net_worth — ликвидные плюс "
        "активы (без долгов), receivable — мне должны, payable — я должен, with_debts — итого с активами и "
        "долгами (net_worth плюс receivable минус payable). Всё в валюте currency, посчитано сервером.",
        {{"date", date_prop("День, ГГГГ-ММ-ДД: итоги на его конец")}, {"currency", currency_prop()}}));
    tools.push_back(tool(
        "net_worth_history",
        std::string(kPeriodFirst) +
            " Динамика итогов net_worth по месяцам или годам периода: на конец каждого бакета liquid, assets, "
            "net_worth, receivable, payable, with_debts. Не больше 60 бакетов.",
        {{"from", from},
         {"to", to},
         {"step", {{"type", "string"}, {"enum", {"month", "year"}}, {"description", "Длина бакета: month или year"}}},
         {"currency", currency_prop()}},
        {"from", "to", "step"}));
    tools.push_back(tool(
        "ask_docs",
        "Отвечает на вопросы «как работает система, приложение или MCP» по описанию системы: как считается "
        "баланс, что делает переоценка, как выпустить MCP-токен. Возвращает answer и sources (разделы описания). "
        "Цифры по тратам, балансам и операциям не отдаёт — для них есть другие инструменты.",
        {{"question", {{"type", "string"},
                       {"maxLength", kMaxQuestionChars},
                       {"description", "Вопрос о том, как устроена система или приложение, до 1000 символов"}}}},
        {"question"}));
    return {{"tools", tools}};
}

const json& registry() {
    static const json r = build_registry();
    return r;
}

const json* schema_of(const std::string& name) {
    for (const auto& t : registry()["tools"]) {
        if (t["name"] == name) return &t["inputSchema"];
    }
    return nullptr;
}

std::size_t utf8_chars(const std::string& s) {
    std::size_t n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

void check_value(const std::string& key, const json& value, const json& schema) {
    const std::string type = schema["type"];
    auto bad = [&](const std::string& why) { throw InvalidParams("Аргумент " + key + ": " + why); };
    if (type == "string") {
        if (!value.is_string()) bad("ожидается строка");
        if (schema.contains("enum")) {
            bool found = false;
            for (const auto& e : schema["enum"]) found = found || e == value;
            if (!found) bad("допустимы только " + schema["enum"].dump());
        }
        if (schema.contains("maxLength") && utf8_chars(value.get<std::string>()) > schema["maxLength"].get<std::size_t>()) {
            bad("не длиннее " + schema["maxLength"].dump() + " символов");
        }
    } else if (type == "boolean") {
        if (!value.is_boolean()) bad("ожидается true или false");
    } else if (type == "integer") {
        bool integral =value.is_number_integer() ||
                        (value.is_number_float() && value.get<double>() == static_cast<double>(static_cast<long long>(value.get<double>())));
        if (!integral) bad("ожидается целое число");
        long long v = value.is_number_integer() ? value.get<long long>() : static_cast<long long>(value.get<double>());
        if (schema.contains("minimum") && v < schema["minimum"].get<long long>()) bad("не меньше " + schema["minimum"].dump());
        if (schema.contains("maximum") && v > schema["maximum"].get<long long>()) bad("не больше " + schema["maximum"].dump());
    } else if (type == "array") {
        const bool ints = schema["items"]["type"] == "integer";
        const char* expected = ints ? "ожидается массив целых чисел" : "ожидается массив строк";
        if (!value.is_array()) bad(expected);
        if (schema.contains("minItems") && value.size() < schema["minItems"].get<std::size_t>()) bad("пустой массив");
        if (schema.contains("maxItems") && value.size() > schema["maxItems"].get<std::size_t>()) {
            bad("не больше " + schema["maxItems"].dump() + " элементов");
        }
        for (const auto& item : value) {
            if (ints) {
                if (!item.is_number()) bad(expected);
                check_value(key, item, schema["items"]);
            } else if (!item.is_string()) {
                bad(expected);
            } else {
                check_value(key, item, schema["items"]); // maxLength элемента (text)
            }
        }
        if (schema.value("uniqueItems", false)) {
            for (std::size_t i = 0; i < value.size(); ++i) {
                for (std::size_t j = i + 1; j < value.size(); ++j) {
                    if (value[i] == value[j]) bad("значения не должны повторяться");
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Вызов.

struct ToolFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct ReportsDown : std::runtime_error {
    ReportsDown() : std::runtime_error("wallet-report unavailable") {}
};

bool has(const json& args, const char* key) { return args.contains(key) && !args[key].is_null(); }

std::string str_arg(const json& args, const char* key) { return has(args, key) ? args[key].get<std::string>() : ""; }

std::string trim(const std::string& s) {
    std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::string join(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& s : items) out += (out.empty() ? "" : ", ") + s;
    return out;
}

std::string query(const std::string& path, const std::vector<std::pair<std::string, std::string>>& params) {
    std::string out = path;
    char sep = '?';
    for (const auto& [k, v] : params) {
        out += sep + k + "=" + reports::url_encode(v);
        sep = '&';
    }
    return out;
}

struct Period {
    dates::Date from;
    dates::Date to;
    ojson echo() const { return {{"from", dates::to_string(from)}, {"to", dates::to_string(to)}}; }
};

struct Eq {
    std::string iso;
    int precision = 2;
};

dates::Date date_arg(const json& args, const char* key) {
    std::string raw = str_arg(args, key);
    auto d = dates::parse(raw);
    if (!d) {
        throw ToolFailure(std::string("Дата ") + key + " \"" + raw +
                          "\" неверна: нужен существующий день в формате ГГГГ-ММ-ДД.");
    }
    return *d;
}

Period period_arg(const json& args, const char* from_key, const char* to_key) {
    Period p{date_arg(args, from_key), date_arg(args, to_key)};
    if (p.to < p.from) {
        throw ToolFailure(std::string("Период неверен: ") + from_key + " (" + dates::to_string(p.from) + ") позже " +
                          to_key + " (" + dates::to_string(p.to) + ").");
    }
    return p;
}

// Суммы ответа: строка wallet-report по precision валюты, null — нет курса.
ojson amount(const json& v, int precision) {
    if (v.is_string()) return decimal::format_string(v.get<std::string>(), precision);
    return nullptr;
}

std::optional<decimal::Decimal> dec(const json& v) {
    if (!v.is_string()) return std::nullopt;
    return decimal::parse(v.get<std::string>());
}

class Call {
public:
    explicit Call(Context& ctx) : ctx_(ctx) {}

    json fetch(const std::string& path_and_query) {
        reports::Response r = ctx_.reports.get(path_and_query);
        if (r.status != 200 || !r.body.is_object()) {
            // В лог — только путь без query: в query даты и текст поиска.
            std::string path = path_and_query.substr(0, path_and_query.find('?'));
            applog::warn("wallet-report не ответил: " + path,
                         {{"event", "mcp_reports_unavailable"}, {"path", path}, {"status", r.status}});
            throw ReportsDown();
        }
        return std::move(r.body);
    }

    const resolver::Accounts& accounts() {
        if (!accounts_) {
            auto cached = ctx_.directory.accounts(ctx_.reports.key());
            if (cached) {
                accounts_ = std::move(*cached);
            } else {
                load_accounts();
            }
        }
        return *accounts_;
    }

    text::Named category(const std::string& name) { return resolve(name, false); }
    text::Named wallet(const std::string& name) { return resolve(name, true); }

    Eq currency(const json& args) {
        const auto& a = accounts();
        if (a.wallets.empty()) throw ToolFailure(kNoWallets);
        if (!has(args, "currency")) return default_currency();
        std::string raw = args["currency"].get<std::string>();
        std::string iso = trim(raw);
        // Модели часто заполняют необязательный параметр пустой строкой.
        if (iso.empty()) return default_currency();
        for (auto& ch : iso) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        const auto& list = currencies().list;
        for (const auto& c : list) {
            if (c.iso_code == iso) return {c.iso_code, c.precision};
        }
        std::vector<std::string> shown;
        for (const auto& c : list) {
            if (c.show_in_equivalent) shown.push_back(c.iso_code);
        }
        throw ToolFailure("Валюта \"" + raw + "\" не найдена. Есть: " + join(shown) + ".");
    }

    // Валюта по умолчанию (change user-eq-currency), первая подходящая:
    // preferred_eq_currency из настроек пользователя (если она есть в
    // справочнике валют) → EUR, если он есть и не скрыт из эквивалента →
    // валюта первого кошелька. Кошельки уже проверены вызывающим (не пусты).
    // Справочник валют здесь — только подсказка: если wallet-report его не
    // отдал, считаем в валюте первого кошелька, как до user-eq-currency, а не
    // роняем инструмент.
    Eq default_currency() {
        const auto& first = accounts().wallets.front();
        Eq fallback{first.iso_code, first.precision};
        const directory::Currencies* dir = nullptr;
        try {
            dir = &currencies();
        } catch (const ReportsDown&) {
            return fallback;
        }
        if (dir->preferred_eq_currency) {
            for (const auto& c : dir->list) {
                if (c.iso_code == *dir->preferred_eq_currency) return {c.iso_code, c.precision};
            }
        }
        for (const auto& c : dir->list) {
            if (c.iso_code == "EUR" && c.show_in_equivalent) return {c.iso_code, c.precision};
        }
        return fallback;
    }

    // Валюта кошелька по его uuid (у строк /operations только символ).
    std::string wallet_iso(const std::string& wallet_uuid) {
        for (const auto& w : accounts().wallets) {
            if (w.uuid == wallet_uuid) return w.iso_code;
        }
        // Долговые кошельки справочник кошельков не отдаёт (design D1).
        for (const auto& w : extras().debt_wallets) {
            if (w.uuid == wallet_uuid) return w.iso_code;
        }
        return {};
    }

    // Признак актива и долговые кошельки из того же справочника счетов
    // (design D1). Истёк раньше самого справочника — перечитываем его целиком.
    const directory::Extras& extras() {
        if (!extras_) {
            auto cached = ctx_.directory.extras(ctx_.reports.key());
            if (cached) {
                extras_ = std::move(*cached);
            } else {
                load_accounts();
            }
        }
        return *extras_;
    }

    // asset_type кошелька: 0 — ликвидный.
    int asset_type_of(const std::string& wallet_uuid) {
        const auto& m = extras().asset_type;
        auto it = m.find(wallet_uuid);
        return it == m.end() ? 0 : it->second;
    }

    // Контрагент по имени: те же правила, что у кошельков и категорий. Архивные
    // участвуют: долг у них может быть ненулевым.
    text::Named counterparty(const std::string& name) {
        auto items = [this] {
            std::vector<text::Named> out;
            for (const auto& cp : counterparties()) out.push_back({cp.uuid, cp.name});
            return out;
        };
        text::Match m = text::resolve_name(name, items());
        if (m.kind == text::Match::Kind::NotFound && !counterparties_fresh_) {
            // Контрагента могли только что завести в приложении.
            ctx_.directory.drop_counterparties(ctx_.reports.key());
            counterparties_.reset();
            m = text::resolve_name(name, items());
        }
        if (m.kind == text::Match::Kind::Found) return m.found;
        if (m.kind == text::Match::Kind::Ambiguous) {
            std::vector<std::string> names;
            for (const auto& c : m.candidates) names.push_back(c.name);
            throw ToolFailure("\"" + name + "\" подходит к нескольким: " + join(names) + ". Уточните.");
        }
        std::vector<std::string> all;
        for (const auto& n : items()) all.push_back(n.name);
        if (all.empty()) {
            throw ToolFailure("\"" + name + "\" не найдено. Контрагентов пока нет — заведите их в приложении.");
        }
        throw ToolFailure("\"" + name + "\" не найдено. Есть: " + join(all) + ".");
    }

    // Все контрагенты леджера, включая архивных.
    const std::vector<directory::Counterparty>& counterparties() {
        if (!counterparties_) {
            auto cached = ctx_.directory.counterparties(ctx_.reports.key());
            if (cached) {
                counterparties_ = std::move(*cached);
            } else {
                auto parsed = directory::parse_counterparties(
                    fetch("/api/reports/counterparties?include_archived=true"));
                if (!parsed) throw ReportsDown();
                counterparties_ = std::move(*parsed);
                ctx_.directory.put_counterparties(ctx_.reports.key(), *counterparties_);
                counterparties_fresh_ = true;
            }
        }
        return *counterparties_;
    }

private:
    void load_accounts() {
        // С архивными: у закрытого долга кошелёк архивный, а операции по нему
        // остаются — поиск по контрагенту должен их находить. Резолверу имён
        // отдаём только живые строки, как и раньше.
        json body = fetch(query("/api/reports/accounts", {{"include_archived", "true"}}));
        if (!body.contains("accounts") || !body["accounts"].is_array()) throw ReportsDown();
        json live = body;
        live["accounts"] = json::array();
        for (const auto& a : body["accounts"]) {
            if (!a.is_object() || !a.value("is_archived", false)) live["accounts"].push_back(a);
        }
        accounts_ = resolver::parse_accounts(live);
        extras_ = directory::parse_extras(body);
        ctx_.directory.put_accounts(ctx_.reports.key(), *accounts_);
        ctx_.directory.put_extras(ctx_.reports.key(), *extras_);
        fresh_ = true;
    }

    const directory::Currencies& currencies() {
        if (!currencies_) {
            auto cached = ctx_.directory.currencies(ctx_.reports.key());
            if (cached) {
                currencies_ = std::move(*cached);
            } else {
                auto parsed = directory::parse_currencies(fetch("/api/reports/currencies"));
                if (!parsed) throw ReportsDown();
                currencies_ = std::move(*parsed);
                ctx_.directory.put_currencies(ctx_.reports.key(), *currencies_);
            }
        }
        return *currencies_;
    }

    std::vector<text::Named> named(bool wallets) {
        std::vector<text::Named> out;
        if (wallets) {
            for (const auto& w : accounts().wallets) out.push_back({w.uuid, w.name});
        } else {
            for (const auto& c : accounts().categories) out.push_back({c.uuid, c.name});
        }
        return out;
    }

    text::Named resolve(const std::string& name, bool wallets) {
        text::Match m = text::resolve_name(name, named(wallets));
        if (m.kind == text::Match::Kind::NotFound && !fresh_) {
            // Категорию или кошелёк могли только что завести в приложении.
            ctx_.directory.drop_accounts(ctx_.reports.key());
            load_accounts();
            m = text::resolve_name(name, named(wallets));
        }
        // Модель дописывает к имени свой перевод: «Baby Sitter (Няня)». Имя
        // со скобками целиком уже не нашлось — пробуем без пояснения.
        if (m.kind == text::Match::Kind::NotFound) {
            std::string base = without_parenthetical(name);
            if (!base.empty() && base != name) {
                text::Match b = text::resolve_name(base, named(wallets));
                if (b.kind != text::Match::Kind::NotFound) m = b;
            }
        }
        if (m.kind == text::Match::Kind::Found) return m.found;
        if (m.kind == text::Match::Kind::Ambiguous) {
            std::vector<std::string> names;
            for (const auto& c : m.candidates) names.push_back(c.name);
            throw ToolFailure("\"" + name + "\" подходит к нескольким: " + join(names) + ". Уточните.");
        }
        std::vector<std::string> all;
        for (const auto& n : named(wallets)) all.push_back(n.name);
        if (all.empty()) {
            throw ToolFailure(wallets ? std::string(kNoWallets)
                                      : "\"" + name + "\" не найдено. Категорий пока нет — заведите их в приложении.");
        }
        throw ToolFailure("\"" + name + "\" не найдено. Есть: " + join(all) + ".");
    }

    Context& ctx_;
    std::optional<resolver::Accounts> accounts_;
    std::optional<directory::Currencies> currencies_;
    std::optional<directory::Extras> extras_;
    std::optional<std::vector<directory::Counterparty>> counterparties_;
    bool fresh_ = false; // справочник уже загружен в этом вызове
    bool counterparties_fresh_ = false; // справочник контрагентов уже загружен в этом вызове
};

std::vector<text::Named> resolve_all(Call& c, const json& args, const char* key, bool wallets) {
    std::vector<text::Named> out;
    if (!has(args, key)) return out;
    std::unordered_set<std::string> seen;
    for (const auto& item : args[key]) {
        text::Named n = wallets ? c.wallet(item.get<std::string>()) : c.category(item.get<std::string>());
        if (seen.insert(n.uuid).second) out.push_back(n);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Инструменты.

ojson list_categories(Call& c, const json&) {
    ojson names = ojson::array();
    for (const auto& cat : c.accounts().categories) names.push_back(cat.name);
    return {{"categories", names}};
}

// ledger_overview (change add-ledger-overview-tool): что есть в леджере и какое
// сегодня число — чтобы модель не просила период у пользователя. Суммы не
// считаются: даты и число операций — факты wallet-report (/data-range).
constexpr int kMaxMonths = 36; // самый длинный период spending_by_category_by_month
constexpr const char* kOverviewHint =
    "Если пользователь не назвал период, бери data_period. Суммы и средние бери из инструментов, сам не считай.";
constexpr const char* kOverviewEmptyHint = "Операций пока нет — заведите их в приложении.";

// Первое число месяца, самого раннего из kMaxMonths (36) месяцев, которые
// задевает период, заканчивающийся сегодня: при today 2026-11-19 — 2023-12-01.
// Дальше этого spending_by_category_by_month период не принимает.
dates::Date earliest_period_start(const dates::Date& today) {
    int index = today.year * 12 + (today.month - 1) - (kMaxMonths - 1);
    return {index / 12, index % 12 + 1, 1};
}

ojson ledger_overview(Call& c, const Context& ctx) {
    json range = c.fetch("/api/reports/data-range");
    if (!range.contains("operations_count") || !range["operations_count"].is_number_integer() ||
        !range.contains("first_date")) {
        throw ReportsDown();
    }
    const long long count = range["operations_count"].get<long long>();

    const resolver::Accounts& a = c.accounts();
    ojson wallets = ojson::array();
    ojson currencies = ojson::array();
    std::unordered_set<std::string> seen;
    for (const auto& w : a.wallets) {
        wallets.push_back({{"name", w.name}, {"currency", w.iso_code}});
        if (seen.insert(w.iso_code).second) currencies.push_back(w.iso_code);
    }

    ojson period = nullptr;
    if (count > 0) {
        if (!range["first_date"].is_string()) throw ReportsDown();
        auto first = dates::parse(range["first_date"].get<std::string>());
        if (!first) throw ReportsDown();
        dates::Date from = *first;
        dates::Date earliest = earliest_period_start(ctx.today);
        if (from < earliest) from = earliest;
        if (ctx.today < from) from = ctx.today; // операции «из будущего» не делают период обратным
        period = {{"from", dates::to_string(from)}, {"to", dates::to_string(ctx.today)}};
    }

    return {{"today", dates::to_string(ctx.today)},
            {"weekday", dates::weekday_ru(ctx.today)},
            {"data_period", period},
            {"operations_count", count},
            {"wallets", wallets},
            {"currencies", currencies},
            {"default_currency", a.wallets.empty() ? ojson(nullptr) : ojson(c.default_currency().iso)},
            {"hint", count > 0 ? kOverviewHint : kOverviewEmptyHint}};
}

constexpr const char* kWalletsHint =
    "total — только ликвидные кошельки, он не равен сумме всех показанных (активы в него не входят). "
    "Активы — list_assets, долги — list_debts, всё вместе — net_worth.";

// asset_type wallet-report (1 — недвижимость, 2 — авто, 3 — прочее) → строка ответа.
const char* asset_type_name(int asset_type) {
    switch (asset_type) {
    case 1:
        return "real_estate";
    case 2:
        return "vehicle";
    default:
        return "other";
    }
}

// list_wallets и balance: /balance?date=<день после> (граница не включается).
ojson wallets_balance(Call& c, const json& args, const dates::Date& day) {
    Eq eq = c.currency(args);
    std::optional<text::Named> one;
    if (has(args, "wallet")) one = c.wallet(args["wallet"].get<std::string>());

    json body = c.fetch(query("/api/reports/balance", {{"date", dates::balance_date_end_of(day)}, {"eq_currency", eq.iso}}));
    if (!body.contains("accounts") || !body["accounts"].is_array()) throw ReportsDown();
    std::unordered_map<std::string, const json*> rows;
    for (const auto& r : body["accounts"]) {
        if (r.is_object() && r.contains("account_uuid") && r["account_uuid"].is_string()) {
            rows[r["account_uuid"].get<std::string>()] = &r;
        }
    }

    ojson wallets = ojson::array();
    ojson total;
    bool incomplete = false;
    for (const auto& w : c.accounts().wallets) {
        if (one && w.uuid != one->uuid) continue;
        auto it = rows.find(w.uuid);
        json bal = it != rows.end() && it->second->contains("balance") ? (*it->second)["balance"] : json("0");
        ojson row = {{"name", w.name}, {"currency", w.iso_code}, {"balance", amount(bal, w.precision)}};
        // Тип: актив (квартира, машина) или ликвидный. Долговые кошельки
        // справочник сюда не пускает — их остатки в list_debts.
        const int asset = c.asset_type_of(w.uuid);
        row["type"] = asset != 0 ? "asset" : "liquid";
        if (asset != 0) row["asset_type"] = asset_type_name(asset);
        wallets.push_back(std::move(row));
        if (one) {
            json bal_eq = it != rows.end() && it->second->contains("balance_eq") ? (*it->second)["balance_eq"] : json("0");
            total = amount(bal_eq, eq.precision);
            incomplete = total.is_null();
        }
    }
    if (!one) {
        // Итог — total_eq wallet-report: в нём и архивные кошельки, как в вебе.
        total = amount(body.value("total_eq", json("0")), eq.precision);
        incomplete = body.value("incomplete", false);
    }
    ojson out = {{"date", dates::to_string(day)},
                 {"currency", eq.iso},
                 {"wallets", wallets},
                 {"total", total},
                 {"total_scope", one ? "wallet" : "liquid"},
                 {"incomplete", incomplete}};
    if (!one) out["hint"] = kWalletsHint;
    return out;
}

ojson list_wallets(Call& c, const json& args, const Context& ctx) { return wallets_balance(c, args, ctx.today); }

ojson balance(Call& c, const json& args, const Context& ctx) {
    dates::Date day = has(args, "date") ? date_arg(args, "date") : ctx.today;
    return wallets_balance(c, args, day);
}

// ---------------------------------------------------------------------------
// Капитал и долги (change add-capital-and-debt-tools). Суммы — значения
// wallet-report: сервис форматирует их по precision и сравнивает знак, но
// складывает только итог по одному контрагенту (list_debts с counterparty).

// precision строки отчёта: «smallint текстом» или число; нет — 2.
int row_precision(const json& r) {
    if (r.is_object() && r.contains("precision")) {
        const json& p = r["precision"];
        if (p.is_number_integer()) return p.get<int>();
        if (p.is_string()) {
            try {
                return std::stoi(p.get<std::string>());
            } catch (const std::exception&) {
            }
        }
    }
    return 2;
}

// Строка суммы wallet-report без префикса: null — нет курса.
ojson money(const json& row, const char* key, int precision) {
    if (!row.is_object() || !row.contains(key)) return nullptr;
    return amount(row[key], precision);
}

bool is_zero_amount(const json& v) {
    auto d = dec(v);
    return d && d->units == 0;
}

// Направление долга по знаку остатка: «+» — контрагент должен леджеру.
ojson direction_of(const json& balance) {
    auto d = dec(balance);
    if (!d) return nullptr;
    if (d->units > 0) return "owed_to_me";
    if (d->units < 0) return "i_owe";
    return "settled";
}

// Период list_assets и list_debts (design D4): без to — сегодня, без from —
// 1 января года to.
Period report_period(const json& args, const dates::Date& today) {
    dates::Date to = has(args, "to") ? date_arg(args, "to") : today;
    dates::Date from = has(args, "from") ? date_arg(args, "from") : dates::Date{to.year, 1, 1};
    if (to < from) {
        throw ToolFailure("Период неверен: from (" + dates::to_string(from) + ") позже to (" + dates::to_string(to) +
                          ").");
    }
    return {from, to};
}

ojson list_assets(Call& c, const json& args, const Context& ctx) {
    Period p = report_period(args, ctx.today);
    Eq eq = c.currency(args);
    json body = c.fetch(query("/api/reports/assets", {{"from", dates::period_from(p.from)},
                                                      {"to", dates::period_to(p.to)},
                                                      {"eq_currency", eq.iso}}));
    if (!body.contains("assets") || !body["assets"].is_array()) throw ReportsDown();

    ojson assets = ojson::array();
    for (const auto& a : body["assets"]) {
        if (!a.is_object()) continue;
        const int prec = row_precision(a);
        std::string iso = c.wallet_iso(a.value("account_uuid", ""));
        if (iso.empty()) iso = a.value("symbol", "");
        assets.push_back({{"name", a.value("account_name", "")},
                          {"asset_type", asset_type_name(a.value("asset_type", 3))},
                          {"currency", iso},
                          {"is_archived", a.value("is_archived", false)},
                          {"include_in_net_worth", a.value("include_in_net_worth", true)},
                          {"value", money(a, "value", prec)},
                          {"invested", money(a, "invested", prec)},
                          {"revaluation_total", money(a, "revaluation_total", prec)},
                          {"revaluation_period", money(a, "revaluation_period", prec)},
                          {"return_pct", a.contains("return_pct") && a["return_pct"].is_string() ? ojson(a["return_pct"].get<std::string>())
                                                                                                  : ojson(nullptr)},
                          {"value_eq", money(a, "value_eq", eq.precision)},
                          {"invested_eq", money(a, "invested_eq", eq.precision)},
                          {"revaluation_total_eq", money(a, "revaluation_total_eq", eq.precision)},
                          {"revaluation_period_eq", money(a, "revaluation_period_eq", eq.precision)}});
    }
    ojson totals = {{"value_eq", money(body, "value_eq", eq.precision)},
                    {"invested_eq", money(body, "invested_eq", eq.precision)},
                    {"revaluation_total_eq", money(body, "revaluation_total_eq", eq.precision)},
                    {"revaluation_period_eq", money(body, "revaluation_period_eq", eq.precision)}};
    return {{"period", p.echo()}, {"currency", eq.iso}, {"assets", assets}, {"totals", totals},
            {"incomplete", body.value("incomplete", false)}};
}

ojson list_counterparties(Call& c, const json& args) {
    const bool archived = has(args, "include_archived") && args["include_archived"].get<bool>();
    ojson list = ojson::array();
    for (const auto& cp : c.counterparties()) {
        if (cp.is_archived && !archived) continue;
        ojson row = {{"name", cp.name}};
        if (!cp.comment.empty()) row["comment"] = cp.comment;
        if (cp.is_archived) row["is_archived"] = true;
        list.push_back(std::move(row));
    }
    return {{"counterparties", list}};
}

ojson list_debts(Call& c, const json& args, const Context& ctx) {
    Period p = report_period(args, ctx.today);
    std::optional<text::Named> only;
    if (has(args, "counterparty")) only = c.counterparty(args["counterparty"].get<std::string>());
    const bool include_zero = has(args, "include_zero") && args["include_zero"].get<bool>();
    Eq eq = c.currency(args);

    json body = c.fetch(query("/api/reports/debts", {{"from", dates::period_from(p.from)},
                                                     {"to", dates::period_to(p.to)},
                                                     {"eq_currency", eq.iso}}));
    if (!body.contains("counterparties") || !body["counterparties"].is_array()) throw ReportsDown();

    // Итоги по выбранному контрагенту — сумма его кошельков (в отчёте они по
    // всему леджеру): «мне должны» — положительные остатки, «я должен» —
    // модули отрицательных, только пересчитанные в эквивалент.
    decimal::Decimal receivable, payable;
    bool incomplete = false;

    ojson list = ojson::array();
    for (const auto& cp : body["counterparties"]) {
        if (!cp.is_object()) continue;
        if (only && cp.value("counterparty_uuid", "") != only->uuid) continue;
        ojson accounts = ojson::array();
        for (const auto& a : cp.value("accounts", json::array())) {
            if (!a.is_object()) continue;
            if (only) {
                auto eqv = a.contains("balance_to_eq") ? dec(a["balance_to_eq"]) : std::nullopt;
                if (!eqv) {
                    incomplete = true;
                } else if (eqv->units > 0) {
                    receivable = decimal::add(receivable, *eqv);
                } else if (eqv->units < 0) {
                    payable = decimal::sub(payable, *eqv);
                }
            }
            const int prec = row_precision(a);
            const json zero = "0";
            const bool settled = is_zero_amount(a.value("balance_to", zero)) && is_zero_amount(a.value("inflow", zero)) &&
                                 is_zero_amount(a.value("outflow", zero));
            if (settled && !include_zero) continue;
            std::string iso;
            for (const auto& w : c.extras().debt_wallets) {
                if (w.uuid == a.value("account_uuid", "")) iso = w.iso_code;
            }
            if (iso.empty()) iso = a.value("symbol", "");
            ojson row = {{"name", a.value("account_name", "")},
                         {"currency", iso},
                         {"is_archived", a.value("is_archived", false)},
                         {"direction", direction_of(a.value("balance_to", json(nullptr)))},
                         {"due_date", a.contains("due_date") && a["due_date"].is_string() ? ojson(a["due_date"].get<std::string>())
                                                                                          : ojson(nullptr)},
                         {"balance_from", money(a, "balance_from", prec)},
                         {"inflow", money(a, "inflow", prec)},
                         {"outflow", money(a, "outflow", prec)},
                         {"balance_to", money(a, "balance_to", prec)},
                         {"balance_to_eq", money(a, "balance_to_eq", eq.precision)}};
            const std::string comment = a.value("comment", "");
            if (!comment.empty()) {
                row["comment"] = comment.size() > kCommentBytes ? text::truncate_utf8(comment, kCommentBytes - 3) : comment;
            }
            accounts.push_back(std::move(row));
        }
        if (accounts.empty()) continue;
        const json cp_balance = cp.value("balance_eq", json(nullptr));
        list.push_back({{"name", cp.value("name", "")},
                        {"is_archived", cp.value("is_archived", false)},
                        {"direction", direction_of(cp_balance)},
                        {"balance_eq", amount(cp_balance, eq.precision)},
                        {"incomplete", cp.value("incomplete", false)},
                        {"accounts", accounts}});
    }

    ojson out = {{"period", p.echo()}, {"currency", eq.iso}, {"counterparties", list}};
    if (only) {
        out["receivable_eq"] = decimal::format(receivable, eq.precision);
        out["payable_eq"] = decimal::format(payable, eq.precision);
        out["balance_eq"] = decimal::format(decimal::sub(receivable, payable), eq.precision);
        out["incomplete"] = incomplete;
    } else {
        out["receivable_eq"] = money(body, "receivable_eq", eq.precision);
        out["payable_eq"] = money(body, "payable_eq", eq.precision);
        out["balance_eq"] = money(body, "balance_eq", eq.precision);
        out["incomplete"] = body.value("incomplete", false);
    }
    return out;
}

constexpr const char* kNetWorthHint =
    "net_worth — ликвидные кошельки плюс активы, долги в него не входят; with_debts — то же с долгами: "
    "net_worth плюс receivable (мне должны) минус payable (я должен). with_debts — ответ на «сколько я стою "
    "с долгами».";

// Итоги капитала одного ответа /balance или бакета /balance-series.
// nullopt — нет обязательных полей (старый wallet-report без capital-assets
// или debts).
bool has_net_worth_fields(const json& r) {
    for (const char* k : {"total_eq", "capital_eq", "net_worth_eq", "receivable_eq", "payable_eq", "with_debts_eq"}) {
        if (!r.contains(k) || !r[k].is_string()) return false;
    }
    return true;
}

void put_net_worth(ojson& out, const json& r, int precision) {
    out["liquid"] = amount(r["total_eq"], precision);
    out["assets"] = amount(r["capital_eq"], precision);
    out["net_worth"] = amount(r["net_worth_eq"], precision);
    out["receivable"] = amount(r["receivable_eq"], precision);
    out["payable"] = amount(r["payable_eq"], precision);
    // with_debts_eq из wallet-report — ликвидные плюс долги, без активов. Для
    // «сколько я стою с долгами» нужен капитал с активами: net_worth плюс
    // receivable минус payable, считаем из полей этого же ответа.
    const auto nw = decimal::parse(r["net_worth_eq"].get<std::string>());
    const auto recv = decimal::parse(r["receivable_eq"].get<std::string>());
    const auto pay = decimal::parse(r["payable_eq"].get<std::string>());
    if (!nw || !recv || !pay) throw ReportsDown();
    out["with_debts"] = decimal::format(decimal::sub(decimal::add(*nw, *recv), *pay), precision);
    out["incomplete"] = r.value("incomplete", false);
    out["assets_incomplete"] = r.value("capital_incomplete", false);
    out["debts_incomplete"] = r.value("debts_incomplete", false);
}

ojson net_worth(Call& c, const json& args, const Context& ctx) {
    dates::Date day = has(args, "date") ? date_arg(args, "date") : ctx.today;
    Eq eq = c.currency(args);
    json body = c.fetch(query("/api/reports/balance", {{"date", dates::balance_date_end_of(day)}, {"eq_currency", eq.iso}}));
    if (!has_net_worth_fields(body)) throw ReportsDown();
    ojson out = {{"date", dates::to_string(day)}, {"currency", eq.iso}};
    put_net_worth(out, body, eq.precision);
    out["hint"] = kNetWorthHint;
    return out;
}

constexpr int kMaxBuckets = 60;

ojson net_worth_history(Call& c, const json& args) {
    Period p = period_arg(args, "from", "to");
    const std::string step = args["step"].get<std::string>();
    const int buckets = step == "year" ? p.to.year - p.from.year + 1
                                       : (p.to.year * 12 + p.to.month) - (p.from.year * 12 + p.from.month) + 1;
    if (buckets > kMaxBuckets) {
        throw ToolFailure("Период слишком длинный: " + std::to_string(buckets) + " бакетов, не больше " +
                          std::to_string(kMaxBuckets) + ". Сократите период" +
                          (step == "month" ? " или возьмите step year." : "."));
    }
    Eq eq = c.currency(args);
    json body = c.fetch(query("/api/reports/balance-series", {{"from", dates::period_from(p.from)},
                                                              {"to", dates::period_to(p.to)},
                                                              {"step", step},
                                                              {"eq_currency", eq.iso}}));
    if (!body.contains("buckets") || !body["buckets"].is_array()) throw ReportsDown();
    ojson rows = ojson::array();
    for (const auto& b : body["buckets"]) {
        if (!b.is_object() || !has_net_worth_fields(b)) throw ReportsDown();
        ojson row = {{"bucket_start", b.value("bucket_start", "")}, {"bucket_end", b.value("bucket_end", "")}};
        put_net_worth(row, b, eq.precision);
        rows.push_back(std::move(row));
    }
    return {{"period", p.echo()}, {"step", step}, {"currency", eq.iso}, {"buckets", rows}, {"hint", kNetWorthHint}};
}

// Аргументы categories и exclude_categories вместе — ошибка до wallet-report (D5).
void check_category_lists(const json& args) {
    if (has(args, "categories") && has(args, "exclude_categories")) {
        throw ToolFailure("Задайте categories или exclude_categories, не оба.");
    }
}

// Делитель среднего: доли месяцев по дням, в сотых (D3).
struct Months {
    long hundredths = 0;
    std::string text() const { return dates::hundredths_to_string(hundredths); }
    decimal::Decimal value() const { return *decimal::parse(text()); }
};

Months months_of(const std::vector<dates::MonthShare>& shares) { return {dates::months_hundredths(shares)}; }

// avg_per_month = сумма / months (уже округлённый), по precision валюты;
// null — суммы нет (курса не нашлось) или деление невозможно.
ojson average(const std::optional<decimal::Decimal>& sum, const Months& m, int precision) {
    if (!sum) return nullptr;
    auto v = decimal::div(*sum, m.value(), precision);
    return v ? ojson(*v) : ojson(nullptr);
}

// op_count wallet-report: целое; нет поля (wallet-report до
// add-category-month-analytics) — nullopt, в ответе null.
std::optional<long long> op_count(const json& row) {
    if (!row.is_object() || !row.contains("op_count")) return std::nullopt;
    const json& v = row["op_count"];
    if (v.is_number_integer()) return v.get<long long>();
    if (v.is_string()) {
        const std::string raw = v.get<std::string>();
        if (!raw.empty() && std::all_of(raw.begin(), raw.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
            return std::stoll(raw);
        }
    }
    throw ReportsDown(); // поле есть, но не число — ответ не по контракту
}

ojson count_json(const std::optional<long long>& n) { return n ? ojson(*n) : ojson(nullptr); }

std::unordered_set<std::string> uuid_set(const std::vector<text::Named>& v) {
    std::unordered_set<std::string> out;
    for (const auto& n : v) out.insert(n.uuid);
    return out;
}

// Категория периода как кандидат в `similar` (change add-similar-categories-hint).
struct SimilarSource {
    std::string uuid;
    std::string name;
    std::optional<decimal::Decimal> amount; // nullopt — суммы нет (курса не нашлось)
    std::optional<long long> count;
};

constexpr std::size_t kMaxSimilar = 5;

// `similar` нулевой строки: категории той же темы с ненулевым расходом,
// не из skip (выбранные и исключённые), до пяти, по убыванию суммы. Суммы и
// счётчики — значения wallet-report, сервис их сравнивает, но не считает. Нет
// подходящих — пустой массив («проверено, ничего нет»).
ojson similar_categories(const std::string& zero_name, const std::vector<SimilarSource>& pool,
                         const std::unordered_set<std::string>& skip, int precision) {
    std::vector<const SimilarSource*> hits;
    if (themes::theme_mask(zero_name) != 0) {
        for (const auto& s : pool) {
            if (skip.count(s.uuid) || !s.amount || s.amount->units == 0) continue;
            if (themes::same_theme(zero_name, s.name)) hits.push_back(&s);
        }
    }
    std::stable_sort(hits.begin(), hits.end(),
                     [](const SimilarSource* a, const SimilarSource* b) { return a->amount->units > b->amount->units; });
    if (hits.size() > kMaxSimilar) hits.resize(kMaxSimilar);
    ojson out = ojson::array();
    for (const SimilarSource* s : hits) {
        out.push_back({{"category", s->name},
                       {"amount", decimal::format(*s->amount, precision)},
                       {"count", s->count ? ojson(*s->count) : ojson(nullptr)}});
    }
    return out;
}

struct Structure {
    std::vector<std::pair<std::string, std::string>> order;       // uuid, имя — в порядке ответа
    std::unordered_map<std::string, json> amount_eq;               // uuid -> строка или null
    std::unordered_map<std::string, std::optional<long long>> ops; // uuid -> op_count
    bool has_op_count = true; // у всех строк ответа есть op_count (пустой ответ — тоже)
    json total_eq;
    bool incomplete = false;
};

Structure expense_structure(Call& c, const Period& p, const Eq& eq) {
    json body = c.fetch(query("/api/reports/expense-structure", {{"from", dates::period_from(p.from)},
                                                                 {"to", dates::period_to(p.to)},
                                                                 {"eq_currency", eq.iso}}));
    if (!body.contains("categories") || !body["categories"].is_array()) throw ReportsDown();
    Structure s;
    for (const auto& r : body["categories"]) {
        if (!r.is_object() || !r.contains("account_uuid") || !r["account_uuid"].is_string()) continue;
        std::string uuid = r["account_uuid"].get<std::string>();
        s.order.emplace_back(uuid, r.value("account_name", ""));
        s.amount_eq[uuid] = r.contains("amount_eq") ? r["amount_eq"] : json(nullptr);
        s.ops[uuid] = op_count(r);
        if (!s.ops[uuid]) s.has_op_count = false;
    }
    s.total_eq = body.value("total_eq", json("0"));
    s.incomplete = body.value("incomplete", false);
    return s;
}

ojson spending_by_category(Call& c, const json& args) {
    Period p = period_arg(args, "from", "to");
    std::optional<Period> cmp;
    if (has(args, "compare_from") != has(args, "compare_to")) {
        throw ToolFailure("Задайте обе границы периода сравнения — compare_from и compare_to — или ни одной.");
    }
    if (has(args, "compare_from")) cmp = period_arg(args, "compare_from", "compare_to");
    check_category_lists(args);
    Eq eq = c.currency(args);
    std::vector<text::Named> selected = resolve_all(c, args, "categories", false);
    std::unordered_set<std::string> excluded = uuid_set(resolve_all(c, args, "exclude_categories", false));

    Structure now = expense_structure(c, p, eq);
    // Сравнение — вторым вызовом без cmp_*: ответ с cmp_* даёт доли, но не
    // суммы категорий в периоде сравнения (D10).
    std::optional<Structure> before;
    if (cmp) before = expense_structure(c, *cmp, eq);

    std::vector<std::pair<std::string, std::string>> rows_order;
    if (!selected.empty()) {
        for (const auto& n : selected) rows_order.emplace_back(n.uuid, n.name);
    } else {
        std::unordered_set<std::string> seen = excluded;
        for (const auto& r : now.order) {
            if (seen.insert(r.first).second) rows_order.push_back(r);
        }
        if (before) {
            for (const auto& r : before->order) {
                if (seen.insert(r.first).second) rows_order.push_back(r);
            }
        }
    }

    auto value_of = [](const Structure& s, const std::string& uuid) {
        auto it = s.amount_eq.find(uuid);
        return it == s.amount_eq.end() ? json("0") : it->second;
    };
    // Категории нет в ответе — трат не было, 0; строка без op_count — null.
    auto count_of = [](const Structure& s, const std::string& uuid) -> std::optional<long long> {
        auto it = s.ops.find(uuid);
        if (it != s.ops.end()) return it->second;
        return s.has_op_count ? std::optional<long long>(0) : std::nullopt;
    };

    const Months months = months_of(dates::month_fractions(p.from, p.to));
    std::optional<Months> months_before;
    if (cmp) months_before = months_of(dates::month_fractions(cmp->from, cmp->to));

    // Кандидаты для `similar` — все категории периода (не только выбранные).
    std::vector<SimilarSource> similar_pool;
    std::unordered_set<std::string> similar_skip = excluded;
    if (!selected.empty()) {
        for (const auto& n : selected) similar_skip.insert(n.uuid);
        for (const auto& [uuid, name] : now.order) {
            similar_pool.push_back({uuid, name, dec(value_of(now, uuid)), count_of(now, uuid)});
        }
    }

    bool incomplete = false;
    decimal::Decimal total{}, total_before{};
    std::optional<long long> count = 0, count_before = 0;
    ojson rows = ojson::array();
    for (const auto& [uuid, name] : rows_order) {
        json a = value_of(now, uuid);
        ojson row = {{"category", name}, {"amount", amount(a, eq.precision)}};
        auto da = dec(a);
        if (da) {
            total = decimal::add(total, *da);
        } else {
            incomplete = true;
        }
        std::optional<decimal::Decimal> db;
        std::optional<long long> nb;
        if (before) {
            json b = value_of(*before, uuid);
            db = dec(b);
            row["amount_before"] = amount(b, eq.precision);
            row["delta"] = da && db ? ojson(decimal::format(decimal::sub(*da, *db), eq.precision)) : ojson(nullptr);
            if (db) {
                total_before = decimal::add(total_before, *db);
            } else {
                incomplete = true;
            }
            nb = count_of(*before, uuid);
            count_before = count_before && nb ? std::optional<long long>(*count_before + *nb) : std::nullopt;
        }
        // Новые ключи — после прежних: порядок старых полей не меняется (D7).
        std::optional<long long> n = count_of(now, uuid);
        count = count && n ? std::optional<long long>(*count + *n) : std::nullopt;
        row["count"] = count_json(n);
        row["avg_per_month"] = average(da, months, eq.precision);
        if (before) {
            row["count_before"] = count_json(nb);
            row["avg_per_month_before"] = average(db, *months_before, eq.precision);
        }
        // Выбранная категория без расхода — подсказка, где лежит её тема.
        if (!selected.empty() && da && da->units == 0) {
            row["similar"] = similar_categories(name, similar_pool, similar_skip, eq.precision);
        }
        rows.push_back(std::move(row));
    }

    ojson out = {{"period", p.echo()}};
    if (cmp) out["compare_period"] = cmp->echo();
    out["currency"] = eq.iso;
    out["rows"] = rows;
    std::optional<decimal::Decimal> sum, sum_before;
    if (!selected.empty() || !excluded.empty()) {
        // Выбранные или «все, кроме» — точная сумма строк ответа.
        out["total"] = decimal::format(total, eq.precision);
        sum = total;
        if (before) {
            out["total_before"] = decimal::format(total_before, eq.precision);
            sum_before = total_before;
        }
    } else {
        // Все категории — итог периода из SQL (total_eq), а не сумма строк.
        out["total"] = amount(now.total_eq, eq.precision);
        sum = dec(now.total_eq);
        if (before) {
            out["total_before"] = amount(before->total_eq, eq.precision);
            sum_before = dec(before->total_eq);
        }
        incomplete = now.incomplete || (before && before->incomplete);
    }
    out["incomplete"] = incomplete;
    out["count"] = count_json(count);
    out["months"] = months.text();
    out["avg_per_month"] = average(sum, months, eq.precision);
    if (before) {
        out["count_before"] = count_json(count_before);
        out["months_before"] = months_before->text();
        out["avg_per_month_before"] = average(sum_before, *months_before, eq.precision);
    }
    return out;
}

// ---------------------------------------------------------------------------
// spending_by_category_by_month (change add-category-analytics).
// kMaxMonths — выше, рядом с ledger_overview: тот же предел.

struct MonthCell {
    json amount_eq; // строка или null
    std::optional<long long> count;
};

struct MatrixRow {
    std::string uuid;
    std::string name;
    bool has_total = false; // у категории есть свои total_eq и op_count из SQL
    json total_eq;
    std::optional<long long> count;
    std::vector<std::pair<std::string, MonthCell>> months; // "ГГГГ-ММ" -> клетка, в порядке ответа
};

// "2026-06-01" / "2026-06" → "2026-06"; иначе пусто.
std::string month_key(const json& v) {
    if (!v.is_string()) return {};
    std::string raw = v.get<std::string>();
    if (raw.size() < 7 || raw[4] != '-') return {};
    return raw.substr(0, 7);
}

ojson spending_by_category_by_month(Call& c, const json& args) {
    Period p = period_arg(args, "from", "to");
    check_category_lists(args);
    if (dates::months_touched(p.from, p.to) > kMaxMonths) {
        throw ToolFailure("Период — не длиннее 36 месяцев. Разбейте его на части.");
    }
    std::vector<int> moy;
    if (has(args, "months_of_year")) {
        for (const auto& m : args["months_of_year"]) moy.push_back(static_cast<int>(m.get<double>()));
        std::sort(moy.begin(), moy.end());
    }
    auto month_selected = [&](int month) { return moy.empty() || std::binary_search(moy.begin(), moy.end(), month); };

    std::vector<dates::MonthShare> shares;
    std::unordered_set<std::string> selected_keys; // "ГГГГ-ММ" выбранных месяцев периода
    for (const auto& sh : dates::month_fractions(p.from, p.to)) {
        if (!month_selected(sh.month)) continue;
        shares.push_back(sh);
        selected_keys.insert(dates::to_string({sh.year, sh.month, 1}).substr(0, 7));
    }
    if (shares.empty()) throw ToolFailure("В периоде нет выбранных месяцев.");
    const Months months = months_of(shares);

    Eq eq = c.currency(args);
    std::vector<text::Named> selected = resolve_all(c, args, "categories", false);
    std::unordered_set<std::string> excluded = uuid_set(resolve_all(c, args, "exclude_categories", false));

    json body = c.fetch(query("/api/reports/expense-by-category-by-month", {{"from", dates::period_from(p.from)},
                                                                            {"to", dates::period_to(p.to)},
                                                                            {"eq_currency", eq.iso}}));
    if (!body.contains("categories") || !body["categories"].is_array()) throw ReportsDown();
    std::vector<MatrixRow> matrix;
    for (const auto& r : body["categories"]) {
        if (!r.is_object() || !r.contains("account_uuid") || !r["account_uuid"].is_string()) continue;
        MatrixRow row{r["account_uuid"].get<std::string>(), r.value("account_name", ""),
                      // Итог категории — amount_eq из SQL (как у /expense-structure).
                      r.contains("amount_eq") && r.contains("op_count"), r.value("amount_eq", json(nullptr)),
                      op_count(r), {}};
        if (r.contains("months") && r["months"].is_array()) {
            for (const auto& m : r["months"]) {
                std::string key = m.is_object() && m.contains("month_start") ? month_key(m["month_start"]) : "";
                if (key.empty()) throw ReportsDown();
                row.months.emplace_back(key, MonthCell{m.contains("amount_eq") ? m["amount_eq"] : json(nullptr), op_count(m)});
            }
        }
        matrix.push_back(std::move(row));
    }

    std::unordered_map<std::string, const MatrixRow*> by_uuid;
    for (const auto& r : matrix) by_uuid[r.uuid] = &r;

    // Строки ответа: выбранные (и без трат), все кроме исключённых или все.
    std::vector<std::pair<std::string, std::string>> rows_order;
    if (!selected.empty()) {
        for (const auto& n : selected) rows_order.emplace_back(n.uuid, n.name);
    } else {
        for (const auto& r : matrix) {
            if (!excluded.count(r.uuid)) rows_order.emplace_back(r.uuid, r.name);
        }
    }

    // Расход категории за выбранные месяцы: без фильтра месяцев — итог
    // категории из SQL; с фильтром — точная сумма выбранных клеток (D1, D2).
    // Одно правило и для строк ответа, и для кандидатов в `similar`.
    struct Aggregate {
        std::optional<decimal::Decimal> sum = decimal::Decimal{};
        std::optional<long long> n = 0;
        bool any_cell = false;
    };
    auto aggregate = [&](const MatrixRow* src) {
        Aggregate a;
        if (src == nullptr) return a;
        const bool from_sql = moy.empty() && src->has_total;
        if (from_sql) {
            a.sum = dec(src->total_eq);
            a.n = src->count;
        }
        for (const auto& [key, cell] : src->months) {
            if (!selected_keys.count(key)) continue;
            a.any_cell = true;
            if (from_sql) continue;
            auto d = dec(cell.amount_eq);
            a.sum = a.sum && d ? std::optional<decimal::Decimal>(decimal::add(*a.sum, *d)) : std::nullopt;
            a.n = a.n && cell.count ? std::optional<long long>(*a.n + *cell.count) : std::nullopt;
        }
        return a;
    };

    // Кандидаты для `similar` — все категории матрицы за выбранные месяцы.
    std::vector<SimilarSource> similar_pool;
    std::unordered_set<std::string> similar_skip = excluded;
    if (!selected.empty()) {
        for (const auto& n : selected) similar_skip.insert(n.uuid);
        for (const auto& r : matrix) {
            Aggregate a = aggregate(&r);
            similar_pool.push_back({r.uuid, r.name, a.sum, a.n});
        }
    }

    const bool filtered = !selected.empty() || !excluded.empty() || !moy.empty();
    bool incomplete = false;
    decimal::Decimal total{};
    std::optional<long long> count = 0;
    ojson rows = ojson::array();
    for (const auto& [uuid, name] : rows_order) {
        auto it = by_uuid.find(uuid);
        const MatrixRow* src = it == by_uuid.end() ? nullptr : it->second;
        const Aggregate agg = aggregate(src);
        const std::optional<decimal::Decimal>& sum = agg.sum;
        const std::optional<long long>& n = agg.n;
        const bool any_cell = agg.any_cell;
        ojson by_month = ojson::object();
        if (src != nullptr && !selected.empty()) {
            for (const auto& [key, cell] : src->months) {
                if (!selected_keys.count(key)) continue;
                auto d = dec(cell.amount_eq);
                if (!(d && d->units == 0)) by_month[key] = amount(cell.amount_eq, eq.precision);
            }
        }
        // Без categories — только категории с расходом в выбранных месяцах.
        if (selected.empty() && !moy.empty() && !any_cell) continue;

        ojson row = {{"category", name},
                     {"amount", sum ? ojson(decimal::format(*sum, eq.precision)) : ojson(nullptr)},
                     {"count", count_json(n)},
                     {"avg_per_month", average(sum, months, eq.precision)}};
        if (!selected.empty()) row["by_month"] = by_month;
        // Выбранная категория без расхода — подсказка, где лежит её тема.
        if (!selected.empty() && sum && sum->units == 0) {
            row["similar"] = similar_categories(name, similar_pool, similar_skip, eq.precision);
        }
        if (sum) {
            total = decimal::add(total, *sum);
        } else {
            incomplete = true;
        }
        count = count && n ? std::optional<long long>(*count + *n) : std::nullopt;
        rows.push_back(std::move(row));
    }

    ojson out = {{"period", p.echo()}};
    if (!moy.empty()) out["months_of_year"] = moy;
    out["currency"] = eq.iso;
    out["rows"] = rows;
    std::optional<decimal::Decimal> sum_total;
    if (filtered) {
        out["total"] = decimal::format(total, eq.precision);
        sum_total = total;
    } else {
        // Все категории всех месяцев — итог периода из SQL.
        json t = body.value("total_eq", json("0"));
        out["total"] = amount(t, eq.precision);
        sum_total = dec(t);
        incomplete = body.value("incomplete", false);
    }
    out["count"] = count_json(count);
    out["months"] = months.text();
    out["avg_per_month"] = average(sum_total, months, eq.precision);
    out["incomplete"] = incomplete;
    return out;
}

ojson income_expense_by_month(Call& c, const json& args) {
    Period p = period_arg(args, "from", "to");
    Eq eq = c.currency(args);
    json body = c.fetch(query("/api/reports/income-expense-by-month", {{"from", dates::period_from(p.from)},
                                                                       {"to", dates::period_to(p.to)},
                                                                       {"eq_currency", eq.iso}}));
    if (!body.contains("months") || !body["months"].is_array()) throw ReportsDown();
    ojson months = ojson::array();
    for (const auto& m : body["months"]) {
        if (!m.is_object()) continue;
        std::string start = m.value("month_start", "");
        months.push_back({{"month", start.substr(0, 7)},
                          {"income", amount(m.value("income_eq", json("0")), eq.precision)},
                          {"expense", amount(m.value("expense_eq", json("0")), eq.precision)}});
    }
    return {{"period", p.echo()}, {"currency", eq.iso}, {"months", months}, {"incomplete", body.value("incomplete", false)}};
}

std::string op_date(const std::string& raw) {
    std::string d = raw;
    std::replace(d.begin(), d.end(), 'T', ' ');
    return d.substr(0, 16);
}

// Курсор страницы search_operations: «<next_cursor_date>|<next_cursor_uuid>»
// из ответа wallet-report. Проверяем форму до запроса: битый курсор дал бы
// 400 wallet-report, а модель увидела бы «Отчёты временно недоступны» вместо
// подсказки, что делать.
constexpr char kCursorSep = '|';
const char* const kBadCursor = "cursor неверен: передайте next_cursor из прошлого ответа без изменений.";

struct Cursor {
    std::string date; // пусто — первая страница
    std::string uuid;
};

bool is_uuid(const std::string& s) {
    if (s.size() != 36) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : !std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

// Дата курсора — timestamp Postgres текстом («2026-03-04 00:00:00» или с
// дробью секунд); достаточно, что начинается с ГГГГ-ММ-ДД и дальше только
// цифры, пробел/T, «:» и «.».
bool is_cursor_date(const std::string& s) {
    if (s.size() < 10 || s.size() > 26 || !dates::parse(s.substr(0, 10))) return false;
    for (std::size_t i = 10; i < s.size(); ++i) {
        unsigned char ch = static_cast<unsigned char>(s[i]);
        if (!std::isdigit(ch) && ch != ' ' && ch != 'T' && ch != ':' && ch != '.') return false;
    }
    return true;
}

Cursor cursor_arg(const json& args) {
    std::string raw = trim(str_arg(args, "cursor"));
    if (raw.empty()) return {};
    std::size_t sep = raw.find(kCursorSep);
    if (sep == std::string::npos) throw ToolFailure(kBadCursor);
    Cursor c{raw.substr(0, sep), raw.substr(sep + 1)};
    if (!is_cursor_date(c.date) || !is_uuid(c.uuid)) throw ToolFailure(kBadCursor);
    return c;
}

// «Начало истории» для search_operations без from: самая ранняя дата, которую
// принимает dates::parse, — раньше неё операций быть не может. Наружу не
// показывается: в ответе period.from — null («с начала истории»), чтобы
// модель не пересказывала пользователю «с 1900 года».
const dates::Date kHistoryStart{1900, 1, 1};

// Период search_operations: обе границы необязательны (search-default-period).
// to — сегодня в поясе MCP_TZ (ctx.today): модель в LM Studio не видит
// instructions с сегодняшней датой и подставляет выдуманную. Проверка
// порядка границ — та же, что у period_arg.
Period search_period(const json& args, const dates::Date& today, bool& from_given) {
    from_given = has(args, "from");
    Period p{from_given ? date_arg(args, "from") : kHistoryStart, has(args, "to") ? date_arg(args, "to") : today};
    if (p.to < p.from) {
        throw ToolFailure("Период неверен: from (" + dates::to_string(p.from) + ") позже to (" +
                          dates::to_string(p.to) + ").");
    }
    return p;
}

// Варианты подстроки из массива аргумента (text, exclude_text): trim, пустые и
// повторы отбрасываются. Форма и размер массива уже проверены схемой (-32602).
std::vector<std::string> text_variants(const json& args, const char* key) {
    std::vector<std::string> out;
    if (!has(args, key)) return out;
    for (const auto& v : args[key]) {
        std::string t = trim(v.get<std::string>());
        if (!t.empty() && std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
    }
    return out;
}

// Строка {category, count, total} из summary.by_category/other_matches wallet-report.
ojson category_total_row(const json& r, int precision) {
    return {{"category", r.value("category_name", "")},
            {"count", r.value("count", 0)},
            {"total", amount(r.value("total_eq", json("0")), precision)}};
}

constexpr std::size_t kMaxSummaryCategories = 20;

// Среднее число дней между соседними операциями: (last − first) / (count − 1),
// один знак после запятой, половина вверх. Деление двух значений из ответа
// wallet-report — как avg_per_month: суммы по строкам сервис не считает.
std::string avg_interval_days(const dates::Date& first, const dates::Date& last, long long count) {
    const long long den = count - 1;
    const long long num = static_cast<long long>(dates::days_between(first, last)) * 10;
    const long long tenths = (2 * num + den) / (2 * den);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

// summary ответа: даты и разбивка по категориям — по ВСЕМ подходящим операциям
// периода (считает wallet-report), не по странице. Прямые переводы и долги (категории
// нет) в by_category не показываются, но входят в count и total.
ojson search_summary(const json& s, long long count, int precision) {
    ojson out = ojson::object();
    auto date_of = [&](const char* key) -> std::optional<dates::Date> {
        if (!s.contains(key) || !s[key].is_string()) return std::nullopt;
        return dates::parse(s[key].get<std::string>());
    };
    auto first = date_of("first_date");
    auto last = date_of("last_date");
    if (first) out["first_date"] = dates::to_string(*first);
    if (last) out["last_date"] = dates::to_string(*last);
    if (first && last && count >= 2) out["avg_interval_days"] = avg_interval_days(*first, *last, count);

    ojson cats = ojson::array();
    bool truncated = false;
    if (s.contains("by_category") && s["by_category"].is_array()) {
        for (const auto& r : s["by_category"]) {
            if (!r.is_object() || r.value("category_uuid", json(nullptr)).is_null()) continue;
            if (cats.size() >= kMaxSummaryCategories) {
                truncated = true;
                break;
            }
            cats.push_back(category_total_row(r, precision));
        }
    }
    out["by_category"] = std::move(cats);
    if (truncated) out["by_category_truncated"] = true;
    return out;
}

// outside_wallets (change add-wildcard-names, design D2): тот же запрос без
// wallet_uuid и summary, limit=1 — нужны только итоги, их wallet-report считает
// по всем подходящим операциям периода. Без итога (остался только kind: any)
// или при отказе wallet-report подсказки нет: основной ответ уже есть.
std::optional<ojson> outside_wallets(Call& c, const std::vector<std::pair<std::string, std::string>>& params,
                                     int precision) {
    std::vector<std::pair<std::string, std::string>> rest;
    for (const auto& [k, v] : params) {
        if (k == "wallet_uuid" || k == "summary") continue;
        rest.emplace_back(k, k == "limit" ? std::string("1") : v);
    }
    try {
        json body = c.fetch(query("/api/reports/operations", rest));
        if (!body.contains("total_eq") || !body.contains("total_count")) return std::nullopt;
        return ojson{{"count", body["total_count"].get<int>()}, {"total", amount(body["total_eq"], precision)}};
    } catch (const ReportsDown&) {
        return std::nullopt;
    } catch (const json::exception&) {
        return std::nullopt;
    }
}

ojson search_operations(Call& c, const json& args, const Context& ctx) {
    bool from_given = false;
    Period p = search_period(args, ctx.today, from_given);
    check_category_lists(args);
    // Пересечения «кошельки ∩ контрагент» wallet-report не умеет: его wallet_uuid
    // объединяет значения по ИЛИ (design D6).
    if (has(args, "wallets") && has(args, "counterparty")) {
        throw ToolFailure("Задайте wallets или counterparty, не оба.");
    }
    std::string kind = has(args, "kind") ? args["kind"].get<std::string>() : "expense";
    // Варианты текста — повторённым q у wallet-report: ИЛИ и итог по
    // объединению считает SQL (операция под двумя вариантами — один раз).
    // Пустые после trim и повторы отбрасываются.
    std::vector<std::string> qs = text_variants(args, "text");
    // exclude_text — те же правила разбора, уходит повторённым exclude_q.
    std::vector<std::string> exclude_qs = text_variants(args, "exclude_text");
    Cursor cursor = cursor_arg(args);
    int limit = has(args, "limit") ? static_cast<int>(args["limit"].get<double>()) : kDefaultLimit;
    Eq eq = c.currency(args);
    std::vector<text::Named> cats = resolve_all(c, args, "categories", false);
    std::vector<text::Named> excluded = resolve_all(c, args, "exclude_categories", false);
    std::vector<text::Named> wallets = resolve_all(c, args, "wallets", true);
    // counterparty → долговые кошельки контрагента (design D6): wallet_uuid
    // wallet-report принимает кошелёк любой стороны проводки.
    std::vector<text::Named> debt_wallets;
    const bool by_counterparty = has(args, "counterparty");
    if (by_counterparty) {
        const text::Named cp = c.counterparty(args["counterparty"].get<std::string>());
        for (const auto& w : c.extras().debt_wallets) {
            if (w.counterparty_uuid == cp.uuid) debt_wallets.push_back({w.uuid, w.name});
        }
        if (debt_wallets.size() > static_cast<std::size_t>(kMaxNames)) {
            throw ToolFailure("У контрагента \"" + cp.name + "\" слишком много долговых кошельков (больше " +
                              std::to_string(kMaxNames) + ") — поиск по ним невозможен.");
        }
        if (debt_wallets.empty()) {
            // Долгов у контрагента нет — искать нечего, wallet-report не вызываем.
            ojson period = p.echo();
            if (!from_given) period["from"] = nullptr;
            return {{"period", period},
                    {"currency", eq.iso},
                    {"kind", kind},
                    {"operations", ojson::array()},
                    {"has_more", false},
                    {"total", decimal::format(decimal::Decimal{}, eq.precision)},
                    {"count", 0},
                    {"incomplete", false}};
        }
        wallets = debt_wallets;
    }

    auto uuids = [](const std::vector<text::Named>& v) {
        std::string out;
        for (const auto& n : v) out += (out.empty() ? "" : ",") + n.uuid;
        return out;
    };
    std::vector<std::pair<std::string, std::string>> params = {{"from", dates::period_from(p.from)},
                                                               {"to", dates::period_to(p.to)},
                                                               {"eq_currency", eq.iso},
                                                               {"limit", std::to_string(limit)}};
    if (!cats.empty()) params.emplace_back("category_uuid", uuids(cats));
    if (!excluded.empty()) params.emplace_back("exclude_category_uuid", uuids(excluded));
    if (!wallets.empty()) params.emplace_back("wallet_uuid", uuids(wallets));
    if (kind != "any") params.emplace_back("kind", kind);
    for (const auto& q : qs) params.emplace_back("q", q);
    for (const auto& q : exclude_qs) params.emplace_back("exclude_q", q);
    if (!cursor.date.empty()) {
        params.emplace_back("cursor_date", cursor.date);
        params.emplace_back("cursor_uuid", cursor.uuid);
    }
    bool filtered = !cats.empty() || !excluded.empty() || !wallets.empty() || kind != "any" || !qs.empty() ||
                    !exclude_qs.empty();
    // Сводка (даты, разбивка по категориям, совпадения вне категорий) — только при
    // фильтре, там же, где итог: без фильтра нет «подходящих» операций.
    if (filtered) params.emplace_back("summary", "true");

    json body = c.fetch(query("/api/reports/operations", params));
    if (!body.contains("operations") || !body["operations"].is_array()) throw ReportsDown();
    // Итог при фильтре — обязательная часть ответа wallet-report: без него
    // фильтры не применились бы, и показанные строки были бы не те.
    if (filtered && !body.contains("total_eq")) throw ReportsDown();
    // exclude_text старый wallet-report молча проигнорировал бы (неизвестный
    // параметр), и итог оказался бы неотфильтрованным. Новый при exclude_q и
    // summary=true всегда отдаёт summary — по его отсутствию это и видно (design D5).
    if (!exclude_qs.empty() && !(body.contains("summary") && body["summary"].is_object())) throw ReportsDown();

    ojson ops = ojson::array();
    for (const auto& o : body["operations"]) {
        if (!o.is_object()) continue;
        std::string okind = o.value("kind", "");
        int precision = o.contains("precision") && o["precision"].is_number_integer() ? o["precision"].get<int>() : 2;
        const bool direct = okind == "transfer" || okind == "debt"; // кошелёк → кошелёк
        std::string wallet_uuid = direct ? o.value("from_uuid", "") : o.value("wallet_uuid", "");
        std::string iso = c.wallet_iso(wallet_uuid);
        if (iso.empty()) iso = o.value("symbol", "");
        ojson row = {{"date", op_date(o.value("date", ""))},
                     {"kind", okind},
                     {"amount", amount(o.value("amount", json("0")), precision)},
                     {"currency", iso}};
        if (direct) {
            row["from"] = o.value("from_name", "");
            row["to"] = o.value("to_name", "");
            if (okind == "debt") {
                // Имя контрагента по его uuid; справочник недоступен — строка без него.
                try {
                    const std::string cp_uuid = o.contains("counterparty_uuid") && o["counterparty_uuid"].is_string()
                                                    ? o["counterparty_uuid"].get<std::string>()
                                                    : "";
                    for (const auto& cp : c.counterparties()) {
                        if (cp.uuid == cp_uuid) row["counterparty"] = cp.name;
                    }
                } catch (const ReportsDown&) {
                }
            }
        } else {
            row["category"] = o.value("category_name", "");
            row["wallet"] = o.value("wallet_name", "");
        }
        std::string comment = o.value("comment", "");
        if (!comment.empty()) {
            // truncate_utf8 добавляет «…» (3 байта) — режем с запасом.
            row["comment"] = comment.size() > kCommentBytes ? text::truncate_utf8(comment, kCommentBytes - 3) : comment;
        }
        ops.push_back(std::move(row));
    }

    bool has_more = body.value("has_more", false);
    ojson period = p.echo();
    if (!from_given) period["from"] = nullptr; // с начала истории
    ojson out = {{"period", period}, {"currency", eq.iso}, {"kind", kind}, {"operations", ops},
                 {"has_more", has_more}};
    if (has_more) {
        // Курсор wallet-report — пара (дата, uuid) последней отданной строки;
        // модели отдаём одной строкой. has_more без курсора — ответ не по
        // контракту: следующую страницу было бы не запросить.
        std::string d = body.value("next_cursor_date", "");
        std::string u = body.value("next_cursor_uuid", "");
        if (d.empty() || u.empty()) throw ReportsDown();
        out["next_cursor"] = d + kCursorSep + u;
    }
    if (filtered) {
        out["total"] = amount(body["total_eq"], eq.precision);
        // debt: сумма движения без знака (спека wallet-tools «Знак итога поиска»).
        if (kind == "debt") {
            if (auto t = dec(body["total_eq"]); t && t->units < 0) out["total"] = decimal::format(decimal::sub({}, *t), eq.precision);
        }
        out["count"] = body.value("total_count", 0);
        out["incomplete"] = body.value("total_incomplete", false);
        if (body.contains("summary") && body["summary"].is_object()) {
            out["summary"] = search_summary(body["summary"], body.value("total_count", 0), eq.precision);
        }
        // other_matches — только при text + categories (их же условие у wallet-report).
        if (!qs.empty() && !cats.empty() && body.contains("other_matches") && body["other_matches"].is_array()) {
            ojson other = ojson::array();
            for (const auto& r : body["other_matches"]) {
                if (r.is_object()) other.push_back(category_total_row(r, eq.precision));
            }
            out["other_matches"] = std::move(other);
        }
        // Пусто при фильтре по кошелькам — проверить, не лежат ли такие же
        // операции в других (issue #39: модель потеряла Cash в списке из 71).
        if (!wallets.empty() && !by_counterparty && cursor.date.empty() && body.value("total_count", 0) == 0) {
            if (auto outside = outside_wallets(c, params, eq.precision)) out["outside_wallets"] = std::move(*outside);
        }
    }
    return out;
}

Outcome docs_failure(Outcome::Kind kind, std::string text) {
    Outcome out;
    out.kind = kind;
    out.text = std::move(text);
    return out;
}

// ask_docs (спека docs-lookup): JWT для wallet-docs из отдельного кеша, один
// вопрос, ответ как есть. Любой отказ — результат инструмента (isError), а не
// HTTP-ошибка: инструменты данных в той же сессии продолжают работать (D7).
Outcome ask_docs(const json& arguments, DocsContext& docs) {
    const std::string question = trim(arguments["question"].get<std::string>());
    if (question.empty()) return docs_failure(Outcome::Kind::ToolError, kDocsEmptyQuestion);

    mcpaccess::Session session = docs.tokens.get(docs.presented);
    auto exchange_failure = [](const mcpaccess::Session& s) {
        return s.result == auth::Exchange::Result::Invalid
                   ? docs_failure(Outcome::Kind::ToolError, kDocsForbidden)
                   : docs_failure(Outcome::Kind::Unavailable, kDocsUnavailable);
    };
    if (session.result != auth::Exchange::Result::Ok) return exchange_failure(session);

    docsclient::Response r = docs.api.ask(question, session.jwt);
    if (r.status == 401) { // ключ google-auth сменился: один повтор с новым JWT
        session = docs.tokens.refresh(docs.presented);
        if (session.result != auth::Exchange::Result::Ok) return exchange_failure(session);
        r = docs.api.ask(question, session.jwt);
    }

    switch (r.status) {
    case 200: {
        if (!r.body.is_object() || !r.body.contains("answer") || !r.body["answer"].is_string() ||
            !r.body.contains("sources") || !r.body["sources"].is_array()) {
            applog::warn("ответ wallet-docs не по контракту", {{"event", "mcp_docs_unavailable"}});
            return docs_failure(Outcome::Kind::Unavailable, kDocsUnavailable);
        }
        Outcome out;
        out.kind = Outcome::Kind::Ok;
        out.text = json{{"answer", r.body["answer"]}, {"sources", r.body["sources"]}}.dump();
        out.sources = static_cast<int>(r.body["sources"].size());
        return out;
    }
    case 400: {
        std::string reason = r.body.is_object() && r.body.contains("error") && r.body["error"].is_string()
                                 ? r.body["error"].get<std::string>()
                                 : "неверный вопрос";
        return docs_failure(Outcome::Kind::ToolError, "Вопрос не принят: " + reason + ".");
    }
    case 401:
    case 403:
        return docs_failure(Outcome::Kind::ToolError, kDocsForbidden);
    case 429:
        return docs_failure(Outcome::Kind::Unavailable,
                            "Слишком много вопросов, повторите через " +
                                std::to_string(r.retry_after > 0 ? r.retry_after : 60) + " с.");
    default: // 503, прочие 5xx, сеть и таймаут (status 0)
        if (!r.error.empty()) applog::warn(r.error, {{"event", "mcp_docs_unavailable"}});
        return docs_failure(Outcome::Kind::Unavailable, kDocsUnavailable);
    }
}

} // namespace

json list(bool docs_enabled) {
    json out = registry();
    if (!docs_enabled) {
        json kept = json::array();
        for (const auto& t : out["tools"]) {
            if (t["name"] != "ask_docs") kept.push_back(t);
        }
        out["tools"] = std::move(kept);
    }
    return out;
}

bool exists(const std::string& name, bool docs_enabled) {
    if (name == "ask_docs" && !docs_enabled) return false;
    return schema_of(name) != nullptr;
}

std::string without_parenthetical(const std::string& name) {
    std::size_t end = name.find_last_not_of(" \t");
    if (end == std::string::npos || name[end] != ')') return name;
    std::size_t open = name.rfind('(', end);
    if (open == std::string::npos || open == 0) return name; // «(Няня)» целиком — не пояснение
    std::size_t last = name.find_last_not_of(" \t", open - 1);
    if (last == std::string::npos) return name;
    return name.substr(0, last + 1);
}

void validate(const std::string& name, const json& arguments) {
    const json* schema = schema_of(name);
    if (schema == nullptr) throw InvalidParams("Неизвестный инструмент: " + name);
    if (!arguments.is_object()) throw InvalidParams("arguments должен быть объектом");
    const json& props = (*schema)["properties"];
    for (const auto& [key, value] : arguments.items()) {
        if (!props.contains(key)) throw InvalidParams("Неизвестный аргумент: " + key);
        if (value.is_null()) continue;
        check_value(key, value, props[key]);
    }
    if (schema->contains("required")) {
        for (const auto& key : (*schema)["required"]) {
            const std::string k = key.get<std::string>();
            if (!arguments.contains(k) || arguments[k].is_null()) throw InvalidParams("Нет обязательного аргумента: " + k);
        }
    }
}

// "*" — «все» (change add-wildcard-names, design D1): параметр снимается
// целиком, как будто его не передали. Снимать здесь, а не в resolve_all:
// инструменты решают по has(args, ...), отдавать ли similar, by_month и откуда
// брать total, и пустой список вместо отсутствия параметра дал бы пустой ответ.
// Только "*": «все» и all могут быть именами настоящих счетов.
json without_wildcards(const json& arguments) {
    json args = arguments;
    if (!args.is_object()) return args;
    for (const char* key : {"wallets", "categories", "exclude_categories"}) {
        if (!args.contains(key) || !args[key].is_array()) continue;
        for (const auto& item : args[key]) {
            if (item.is_string() && trim(item.get<std::string>()) == kAllNames) {
                args.erase(key);
                break;
            }
        }
    }
    for (const char* key : {"wallet", "counterparty"}) {
        if (args.contains(key) && args[key].is_string() && trim(args[key].get<std::string>()) == kAllNames) {
            args.erase(key);
        }
    }
    return args;
}

Outcome call(const std::string& name, const json& raw_arguments, Context& ctx) {
    if (name == "ask_docs") {
        if (ctx.docs == nullptr) throw InvalidParams("Неизвестный инструмент: " + name);
        validate(name, raw_arguments);
        return ask_docs(raw_arguments, *ctx.docs);
    }
    validate(name, raw_arguments);
    const json arguments = without_wildcards(raw_arguments);
    Call c(ctx);
    Outcome out;
    try {
        ojson result;
        if (name == "ledger_overview") {
            result = ledger_overview(c, ctx);
        } else if (name == "list_wallets") {
            result = list_wallets(c, arguments, ctx);
        } else if (name == "list_categories") {
            result = list_categories(c, arguments);
        } else if (name == "spending_by_category") {
            result = spending_by_category(c, arguments);
        } else if (name == "spending_by_category_by_month") {
            result = spending_by_category_by_month(c, arguments);
        } else if (name == "income_expense_by_month") {
            result = income_expense_by_month(c, arguments);
        } else if (name == "balance") {
            result = balance(c, arguments, ctx);
        } else if (name == "search_operations") {
            result = search_operations(c, arguments, ctx);
        } else if (name == "list_assets") {
            result = list_assets(c, arguments, ctx);
        } else if (name == "list_debts") {
            result = list_debts(c, arguments, ctx);
        } else if (name == "list_counterparties") {
            result = list_counterparties(c, arguments);
        } else if (name == "net_worth") {
            result = net_worth(c, arguments, ctx);
        } else if (name == "net_worth_history") {
            result = net_worth_history(c, arguments);
        }
        out.kind = Outcome::Kind::Ok;
        out.text = result.dump();
    } catch (const ToolFailure& e) {
        out.kind = Outcome::Kind::ToolError;
        out.text = e.what();
    } catch (const ReportsDown&) {
        out.kind = Outcome::Kind::Unavailable;
        out.text = kReportsUnavailable;
    } catch (const json::exception& e) {
        // Поле ответа wallet-report не того типа — ответ не по контракту.
        applog::warn(std::string("ответ wallet-report не по контракту: ") + e.what(),
                     {{"event", "mcp_reports_unavailable"}, {"tool", name}});
        out.kind = Outcome::Kind::Unavailable;
        out.text = kReportsUnavailable;
    }
    return out;
}

} // namespace tools
