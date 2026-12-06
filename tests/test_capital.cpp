// Капитал и долги (change add-capital-and-debt-tools, спека capital-and-debts):
// инструменты на фейковом wallet-report.
#include "directory.hpp"
#include "fakes.hpp"
#include "nlohmann/json.hpp"
#include "test_framework.hpp"
#include "tools.hpp"

using nlohmann::json;

namespace {

json cap_wallet(const char* uuid, const char* name, const char* iso, json asset_type, json counterparty_uuid) {
    return {{"uuid", uuid},
            {"name", name},
            {"kind", "wallet"},
            {"system_kind", 0},
            {"is_archived", false},
            {"icon_sha256", ""},
            {"currency_uuid", std::string("c-") + iso},
            {"iso_code", iso},
            {"symbol", iso},
            {"precision", "2"},
            {"asset_type", asset_type},
            {"include_in_net_worth", true},
            {"counterparty_uuid", counterparty_uuid}};
}

// Наличные (RUB), Revolut (EUR) + актив «Квартира» + долговые кошельки Ивана
// (EUR) и Петра (RUB).
json capital_accounts() {
    json body = fakes::accounts_body();
    body["accounts"].push_back(cap_wallet("w-flat", "Квартира", "RUB", 1, nullptr));
    body["accounts"].push_back(cap_wallet("w-debt-ivan", "Заём Ивану", "EUR", nullptr, "cp-ivan"));
    body["accounts"].push_back(cap_wallet("w-debt-petr", "Долг Петру", "RUB", nullptr, "cp-petr"));
    return body;
}

json counterparty(const char* uuid, const char* name, bool archived = false, const char* comment = "") {
    return {{"uuid", uuid}, {"name", name}, {"comment", comment}, {"is_archived", archived}, {"icon_uuid", nullptr},
            {"icon_sha256", nullptr}};
}

json counterparties_body() {
    return {{"counterparties",
             {counterparty("cp-ivan", "Иван", false, "друг"), counterparty("cp-petr", "Пётр"),
              counterparty("cp-anna", "Анна", true), counterparty("cp-igor", "Игорь")}}};
}

json debt_account(const char* uuid, const char* name, const char* bal_from, const char* inflow, const char* outflow,
                  const char* bal_to, json bal_to_eq, json due = nullptr) {
    return {{"account_uuid", uuid},       {"account_name", name}, {"is_archived", false},
            {"currency_uuid", "c-RUB"},   {"symbol", "RUB"},      {"precision", "2"},
            {"due_date", due},            {"comment", ""},        {"balance_from", bal_from},
            {"inflow", inflow},           {"outflow", outflow},   {"balance_to", bal_to},
            {"balance_to_eq", bal_to_eq}, {"inflow_eq", inflow},  {"outflow_eq", outflow}};
}

// Иван должен 500, леджер должен Петру 200, Анна — закрытый долг без движения.
json debts_body() {
    return {{"counterparties",
             {{{"counterparty_uuid", "cp-ivan"},
               {"name", "Иван"},
               {"is_archived", false},
               {"balance_eq", "500"},
               {"incomplete", false},
               {"accounts", {debt_account("w-debt-ivan", "Заём Ивану", "200", "300", "0", "500", "500", "2026-12-31")}}},
              {{"counterparty_uuid", "cp-petr"},
               {"name", "Пётр"},
               {"is_archived", false},
               {"balance_eq", "-200"},
               {"incomplete", false},
               {"accounts", {debt_account("w-debt-petr", "Долг Петру", "-200", "0", "0", "-200", "-200")}}},
              {{"counterparty_uuid", "cp-anna"},
               {"name", "Анна"},
               {"is_archived", true},
               {"balance_eq", "0"},
               {"incomplete", false},
               {"accounts", {debt_account("w-debt-anna", "Заём Анне", "0", "0", "0", "0", "0")}}}}},
            {"receivable_eq", "500"},
            {"payable_eq", "200"},
            {"balance_eq", "300"},
            {"incomplete", false},
            {"eq_currency_uuid", "c-RUB"}};
}

json net_worth_fields(const char* liquid, const char* capital, const char* nw, const char* recv, const char* pay,
                      const char* with_debts, bool debts_incomplete = false) {
    return {{"total_eq", liquid},          {"incomplete", false},
            {"capital_eq", capital},       {"capital_incomplete", false},
            {"net_worth_eq", nw},          {"receivable_eq", recv},
            {"payable_eq", pay},           {"debts_incomplete", debts_incomplete},
            {"with_debts_eq", with_debts}, {"eq_currency_uuid", "c-RUB"}};
}

struct Env {
    fakes::FakeAuth auth;
    fakes::FakeReports reports;
    fakes::ManualClock clock;
    mcpaccess::TokenCache tokens{auth};
    directory::Cache directory{clock.fn()};

    Env() {
        reports.set("/api/reports/accounts", capital_accounts());
        reports.set("/api/reports/counterparties", counterparties_body());
        reports.set("/api/reports/currencies", fakes::currencies_body());
    }

    tools::Outcome call(const std::string& name, const json& args) {
        mcpaccess::UserReports ur(reports, tokens, fakes::token(), tokens.get(fakes::token()));
        tools::Context ctx{ur, directory, *dates::parse("2026-10-31")};
        return tools::call(name, args, ctx);
    }
    json ok(const std::string& name, const json& args) {
        tools::Outcome o = call(name, args);
        if (o.kind != tools::Outcome::Kind::Ok) {
            ::testing::report_failure("ожидался ok, получено: " + o.text, __FILE__, __LINE__);
            return json::object();
        }
        return json::parse(o.text);
    }
    std::string error(const std::string& name, const json& args) {
        tools::Outcome o = call(name, args);
        if (o.kind != tools::Outcome::Kind::ToolError) {
            ::testing::report_failure("ожидался tool_error, получено: " + o.text, __FILE__, __LINE__);
        }
        return o.text;
    }
    bool unavailable(const std::string& name, const json& args) {
        tools::Outcome o = call(name, args);
        return o.kind == tools::Outcome::Kind::Unavailable && o.text == tools::kReportsUnavailable;
    }
};

bool contains(const std::string& haystack, const std::string& needle) { return haystack.find(needle) != std::string::npos; }

} // namespace

// ---------------------------------------------------------------------------
// Справочник: типы кошельков и контрагенты (задачи 1.1, 1.2).

TEST(capital_parse_extras) {
    json body = capital_accounts();
    body["accounts"].push_back(cap_wallet("w-car", "Авто", "RUB", 2, nullptr));
    json archived = cap_wallet("w-old", "Старая", "RUB", 3, nullptr);
    archived["is_archived"] = true;
    body["accounts"].push_back(archived);
    // Закрытый долг: кошелёк архивный, но операции по нему остаются — кошелёк нужен поиску по контрагенту.
    json closed_debt = cap_wallet("w-debt-closed", "Закрытый", "EUR", nullptr, "cp-closed");
    closed_debt["is_archived"] = true;
    body["accounts"].push_back(closed_debt);
    directory::Extras x = directory::parse_extras(body);
    CHECK_EQ(x.asset_type.size(), 2u);
    CHECK_EQ(x.asset_type["w-flat"], 1);
    CHECK_EQ(x.asset_type["w-car"], 2);
    CHECK(x.asset_type.count("w-cash") == 0); // ликвидный
    CHECK(x.asset_type.count("w-old") == 0);  // архивный
    REQUIRE(x.debt_wallets.size() == 3u);
    CHECK_EQ(x.debt_wallets[0].uuid, "w-debt-ivan");
    CHECK_EQ(x.debt_wallets[0].counterparty_uuid, "cp-ivan");
    CHECK_EQ(x.debt_wallets[0].iso_code, "EUR");
    CHECK_EQ(x.debt_wallets[1].counterparty_uuid, "cp-petr");
    CHECK_EQ(x.debt_wallets[2].uuid, "w-debt-closed"); // архивный долговой остаётся
}

TEST(capital_parse_extras_old_report_without_fields) {
    directory::Extras x = directory::parse_extras(fakes::accounts_body());
    CHECK(x.asset_type.empty());
    CHECK(x.debt_wallets.empty());
    CHECK(directory::parse_extras(json::array()).debt_wallets.empty());
}

TEST(capital_extras_cached_with_accounts) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    // Справочник счетов с признаками активов и долгов читается один раз.
    e.ok("list_debts", {{"counterparty", "Иван"}});
    e.ok("list_debts", {{"counterparty", "Иван"}});
    CHECK_EQ(e.reports.count("/api/reports/accounts"), 1);
    CHECK_EQ(e.reports.count("/api/reports/counterparties"), 1);
    e.clock.advance(std::chrono::seconds(59));
    e.ok("list_counterparties", json::object());
    CHECK_EQ(e.reports.count("/api/reports/counterparties"), 1);
    e.clock.advance(std::chrono::seconds(2));
    e.ok("list_debts", {{"counterparty", "Иван"}});
    CHECK_EQ(e.reports.count("/api/reports/accounts"), 2);
    CHECK_EQ(e.reports.count("/api/reports/counterparties"), 2);
}

TEST(capital_counterparty_names) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    // Префикс, регистр и ё = е.
    json ivan = e.ok("list_debts", {{"counterparty", "ива"}});
    CHECK_EQ(ivan["counterparties"].size(), 1u);
    CHECK_EQ(ivan["counterparties"][0]["name"], "Иван");
    json petr = e.ok("list_debts", {{"counterparty", "ПЕТР"}});
    CHECK_EQ(petr["counterparties"][0]["name"], "Пётр");
    // Архивный контрагент участвует в поиске имени.
    json anna = e.ok("list_debts", {{"counterparty", "Анна"}, {"include_zero", true}});
    CHECK_EQ(anna["counterparties"][0]["name"], "Анна");

    std::string many = e.error("list_debts", {{"counterparty", "и"}});
    CHECK(contains(many, "\"и\" подходит к нескольким"));
    CHECK(contains(many, "Иван"));
    CHECK(contains(many, "Игорь"));
    CHECK(contains(many, "Уточните."));

    CHECK_EQ(e.error("list_debts", {{"counterparty", "Сергей"}}),
             "\"Сергей\" не найдено. Есть: Иван, Пётр, Анна, Игорь.");

    // "*" — все: фильтр снимается.
    json all = e.ok("list_debts", {{"counterparty", "*"}});
    CHECK_EQ(all["counterparties"].size(), 2u);
}

TEST(capital_counterparty_added_just_now) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    e.ok("list_counterparties", json::object()); // справочник в кеше
    json with_new = counterparties_body();
    with_new["counterparties"].push_back(counterparty("cp-new", "Сергей"));
    e.reports.set("/api/reports/counterparties", with_new);
    // Нового контрагента в кеше нет — справочник перечитывается один раз.
    tools::Outcome o = e.call("list_debts", {{"counterparty", "Сергей"}});
    CHECK(o.kind == tools::Outcome::Kind::Ok);
    CHECK_EQ(e.reports.count("/api/reports/counterparties"), 2);
}

TEST(capital_no_counterparties_at_all) {
    Env e;
    e.reports.set("/api/reports/counterparties", {{"counterparties", json::array()}});
    CHECK_EQ(e.error("list_debts", {{"counterparty", "Иван"}}),
             "\"Иван\" не найдено. Контрагентов пока нет — заведите их в приложении.");
}

// ---------------------------------------------------------------------------
// list_wallets и balance (задача 2.1).

TEST(capital_list_wallets_marks_assets_and_hides_debts) {
    Env e;
    e.reports.set("/api/reports/balance",
                  {{"accounts",
                    {{{"account_uuid", "w-flat"}, {"account_name", "Квартира"}, {"currency_uuid", "c-RUB"},
                      {"symbol", "RUB"}, {"precision", 2}, {"balance", "6000000"}, {"balance_eq", "6000000"}}}},
                   {"total_eq", "1000"},
                   {"incomplete", false},
                   {"eq_currency_uuid", "c-RUB"}});
    json r = e.ok("list_wallets", json::object());
    REQUIRE(r["wallets"].size() == 3u); // Наличные, Revolut, Квартира: долговых нет
    CHECK_EQ(r["wallets"][0]["type"], "liquid");
    CHECK(!r["wallets"][0].contains("asset_type"));
    CHECK_EQ(r["wallets"][2]["name"], "Квартира");
    CHECK_EQ(r["wallets"][2]["type"], "asset");
    CHECK_EQ(r["wallets"][2]["asset_type"], "real_estate");
    CHECK_EQ(r["wallets"][2]["balance"], "6000000.00");
    CHECK_EQ(r["total"], "1000.00");
    CHECK_EQ(r["total_scope"], "liquid");
    CHECK(contains(r["hint"].get<std::string>(), "net_worth"));
}

TEST(capital_balance_one_asset) {
    Env e;
    e.reports.set("/api/reports/balance",
                  {{"accounts",
                    {{{"account_uuid", "w-flat"}, {"account_name", "Квартира"}, {"currency_uuid", "c-RUB"},
                      {"symbol", "RUB"}, {"precision", 2}, {"balance", "6000000"}, {"balance_eq", "6000000"}}}},
                   {"total_eq", "1000"},
                   {"incomplete", false},
                   {"eq_currency_uuid", "c-RUB"}});
    json r = e.ok("balance", {{"wallet", "Квартира"}});
    REQUIRE(r["wallets"].size() == 1u);
    CHECK_EQ(r["wallets"][0]["type"], "asset");
    CHECK_EQ(r["total"], "6000000.00");
    CHECK_EQ(r["total_scope"], "wallet");
    CHECK(!r.contains("hint"));
}

// ---------------------------------------------------------------------------
// list_assets (задача 3).

static json assets_body() {
    json flat = {{"account_uuid", "w-flat"}, {"account_name", "Квартира"}, {"is_archived", false}, {"icon_sha256", ""},
                 {"asset_type", 1}, {"include_in_net_worth", true}, {"currency_uuid", "c-RUB"}, {"symbol", "RUB"},
                 {"precision", "2"}, {"invested", "5000000"}, {"revaluation_total", "1000000"},
                 {"revaluation_period", "200000"}, {"value", "6000000"}, {"invested_eq", "5000000"},
                 {"revaluation_total_eq", "1000000"}, {"revaluation_period_eq", "200000"}, {"value_eq", "6000000"},
                 {"return_pct", "20.0"}};
    json car = {{"account_uuid", "w-car"}, {"account_name", "Авто"}, {"is_archived", false}, {"icon_sha256", ""},
                {"asset_type", 2}, {"include_in_net_worth", false}, {"currency_uuid", "c-USD"}, {"symbol", "USD"},
                {"precision", "2"}, {"invested", "0"}, {"revaluation_total", "0"}, {"revaluation_period", "0"},
                {"value", "9000"}, {"invested_eq", nullptr}, {"revaluation_total_eq", nullptr},
                {"revaluation_period_eq", nullptr}, {"value_eq", nullptr}, {"return_pct", nullptr}};
    return {{"assets", {flat, car}}, {"invested_eq", "5000000"}, {"revaluation_total_eq", "1000000"},
            {"revaluation_period_eq", "200000"}, {"value_eq", "6000000"}, {"incomplete", true},
            {"eq_currency_uuid", "c-RUB"}};
}

TEST(capital_list_assets) {
    Env e;
    e.reports.set("/api/reports/assets", assets_body());
    json r = e.ok("list_assets", json::object());
    // Период по умолчанию: to — сегодня, from — 1 января года to.
    const std::string q = e.reports.last("/api/reports/assets");
    CHECK(contains(q, "from=2026-01-01"));
    CHECK(contains(q, "to=2026-10-31"));
    CHECK(contains(q, "eq_currency=EUR") || contains(q, "eq_currency=RUB"));
    CHECK_EQ(r["period"], (json{{"from", "2026-01-01"}, {"to", "2026-10-31"}}));
    REQUIRE(r["assets"].size() == 2u);
    const json& flat = r["assets"][0];
    CHECK_EQ(flat["name"], "Квартира");
    CHECK_EQ(flat["asset_type"], "real_estate");
    CHECK_EQ(flat["currency"], "RUB");
    CHECK_EQ(flat["value"], "6000000.00");
    CHECK_EQ(flat["invested"], "5000000.00");
    CHECK_EQ(flat["revaluation_total"], "1000000.00");
    CHECK_EQ(flat["revaluation_period"], "200000.00");
    CHECK_EQ(flat["return_pct"], "20.0");
    CHECK_EQ(flat["include_in_net_worth"], true);
    // Нет курса: строка есть, суммы в эквиваленте null, ответ неполный.
    const json& car = r["assets"][1];
    CHECK_EQ(car["asset_type"], "vehicle");
    CHECK_EQ(car["currency"], "USD"); // нет в справочнике кошельков — по символу
    CHECK_EQ(car["value"], "9000.00");
    CHECK(car["value_eq"].is_null());
    CHECK(car["return_pct"].is_null());
    CHECK_EQ(car["include_in_net_worth"], false);
    CHECK_EQ(r["totals"]["value_eq"], "6000000.00");
    CHECK_EQ(r["incomplete"], true);
}

TEST(capital_list_assets_explicit_period_and_currency) {
    Env e;
    e.reports.set("/api/reports/assets", assets_body());
    json r = e.ok("list_assets", {{"from", "2026-07-01"}, {"to", "2026-09-30"}, {"currency", "rub"}});
    const std::string q = e.reports.last("/api/reports/assets");
    CHECK(contains(q, "from=2026-07-01"));
    CHECK(contains(q, "to=2026-09-30"));
    CHECK(contains(q, "eq_currency=RUB"));
    CHECK_EQ(r["currency"], "RUB");
}

TEST(capital_list_assets_none) {
    Env e;
    e.reports.set("/api/reports/assets",
                  {{"assets", json::array()}, {"invested_eq", "0"}, {"revaluation_total_eq", "0"},
                   {"revaluation_period_eq", "0"}, {"value_eq", "0"}, {"incomplete", false},
                   {"eq_currency_uuid", "c-RUB"}});
    json r = e.ok("list_assets", json::object());
    CHECK_EQ(r["assets"].size(), 0u);
    CHECK_EQ(r["totals"]["value_eq"], "0.00");
    CHECK_EQ(r["incomplete"], false);
}

TEST(capital_list_assets_errors) {
    Env e;
    e.reports.set("/api/reports/assets", assets_body());
    CHECK(contains(e.error("list_assets", {{"from", "2026-12-01"}}), "Период неверен"));
    CHECK(contains(e.error("list_assets", {{"from", "2026-02-30"}}), "Дата from"));
    CHECK(contains(e.error("list_assets", {{"currency", "ZZZ"}}), "Валюта"));
    CHECK_EQ(e.reports.count("/api/reports/assets"), 0);
}

TEST(capital_list_assets_unavailable) {
    Env e;
    e.reports.set("/api/reports/assets", {{"error", "not found"}}, 404);
    CHECK(e.unavailable("list_assets", json::object()));
    e.reports.set("/api/reports/assets", {{"something", 1}});
    CHECK(e.unavailable("list_assets", json::object()));
    // Остальные инструменты работают как прежде.
    CHECK(e.ok("list_counterparties", json::object()).contains("counterparties"));
}

// ---------------------------------------------------------------------------
// list_counterparties и list_debts (задача 4).

TEST(capital_list_counterparties) {
    Env e;
    json r = e.ok("list_counterparties", json::object());
    CHECK_EQ(r["counterparties"].size(), 3u); // без архивной «Анны»
    CHECK_EQ(r["counterparties"][0]["name"], "Иван");
    CHECK_EQ(r["counterparties"][0]["comment"], "друг");
    CHECK(contains(e.reports.last("/api/reports/counterparties"), "include_archived=true")); // кеш общий, фильтр у нас

    json with_archived = e.ok("list_counterparties", {{"include_archived", true}});
    CHECK_EQ(with_archived["counterparties"].size(), 4u);
    CHECK_EQ(with_archived["counterparties"][2]["name"], "Анна");
    CHECK_EQ(with_archived["counterparties"][2]["is_archived"], true);
}

TEST(capital_list_counterparties_empty) {
    Env e;
    e.reports.set("/api/reports/counterparties", {{"counterparties", json::array()}});
    CHECK_EQ(e.ok("list_counterparties", json::object())["counterparties"].size(), 0u);
}

TEST(capital_list_debts) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    json r = e.ok("list_debts", json::object());
    const std::string q = e.reports.last("/api/reports/debts");
    CHECK(contains(q, "from=2026-01-01"));
    CHECK(contains(q, "to=2026-10-31"));
    REQUIRE(r["counterparties"].size() == 2u); // закрытая Анна скрыта
    const json& ivan = r["counterparties"][0];
    CHECK_EQ(ivan["name"], "Иван");
    CHECK_EQ(ivan["direction"], "owed_to_me");
    CHECK_EQ(ivan["balance_eq"], "500.00");
    const json& loan = ivan["accounts"][0];
    CHECK_EQ(loan["name"], "Заём Ивану");
    CHECK_EQ(loan["currency"], "EUR"); // валюта — из справочника счетов
    CHECK_EQ(loan["direction"], "owed_to_me");
    CHECK_EQ(loan["due_date"], "2026-12-31");
    CHECK_EQ(loan["balance_from"], "200.00");
    CHECK_EQ(loan["inflow"], "300.00");
    CHECK_EQ(loan["outflow"], "0.00");
    CHECK_EQ(loan["balance_to"], "500.00");
    const json& petr = r["counterparties"][1];
    CHECK_EQ(petr["name"], "Пётр");
    CHECK_EQ(petr["direction"], "i_owe");
    CHECK(petr["accounts"][0]["due_date"].is_null());
    CHECK_EQ(petr["accounts"][0]["balance_to"], "-200.00");
    CHECK_EQ(r["receivable_eq"], "500.00");
    CHECK_EQ(r["payable_eq"], "200.00");
    CHECK_EQ(r["balance_eq"], "300.00");
    CHECK_EQ(r["incomplete"], false);
}

TEST(capital_list_debts_include_zero) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    json r = e.ok("list_debts", {{"include_zero", true}});
    REQUIRE(r["counterparties"].size() == 3u);
    CHECK_EQ(r["counterparties"][2]["name"], "Анна");
    CHECK_EQ(r["counterparties"][2]["direction"], "settled");
    CHECK_EQ(r["counterparties"][2]["is_archived"], true);
}

TEST(capital_list_debts_one_counterparty_totals) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    json ivan = e.ok("list_debts", {{"counterparty", "иван"}});
    REQUIRE(ivan["counterparties"].size() == 1u);
    // Итоги — по нему одному, а не общие итоги отчёта.
    CHECK_EQ(ivan["receivable_eq"], "500.00");
    CHECK_EQ(ivan["payable_eq"], "0.00");
    CHECK_EQ(ivan["balance_eq"], "500.00");
    json petr = e.ok("list_debts", {{"counterparty", "пётр"}});
    CHECK_EQ(petr["receivable_eq"], "0.00");
    CHECK_EQ(petr["payable_eq"], "200.00");
    CHECK_EQ(petr["balance_eq"], "-200.00");
}

TEST(capital_list_debts_no_rate) {
    Env e;
    json body = debts_body();
    body["counterparties"][0]["accounts"][0]["balance_to_eq"] = nullptr;
    body["counterparties"][0]["balance_eq"] = nullptr;
    body["counterparties"][0]["incomplete"] = true;
    body["incomplete"] = true;
    e.reports.set("/api/reports/debts", body);
    json all = e.ok("list_debts", json::object());
    CHECK(all["counterparties"][0]["balance_eq"].is_null());
    CHECK(all["counterparties"][0]["direction"].is_null());
    CHECK_EQ(all["counterparties"][0]["accounts"][0]["direction"], "owed_to_me"); // знак — по остатку кошелька
    CHECK_EQ(all["incomplete"], true);
    json one = e.ok("list_debts", {{"counterparty", "Иван"}});
    CHECK_EQ(one["incomplete"], true);
    CHECK_EQ(one["receivable_eq"], "0.00"); // без курса в итог не входит
}

TEST(capital_list_debts_kopecks) {
    Env e;
    json body = debts_body();
    body["counterparties"][0]["accounts"] = {debt_account("w-debt-ivan", "Заём Ивану", "0", "0.30", "0", "0.30", "0.30"),
                                              debt_account("w-debt-ivan2", "Заём 2", "0", "0.10", "0", "0.10", "0.10")};
    e.reports.set("/api/reports/debts", body);
    json one = e.ok("list_debts", {{"counterparty", "Иван"}});
    CHECK_EQ(one["receivable_eq"], "0.40"); // точная десятичная сумма
}

TEST(capital_list_debts_errors) {
    Env e;
    e.reports.set("/api/reports/debts", debts_body());
    CHECK(contains(e.error("list_debts", {{"from", "2026-12-01"}}), "Период неверен"));
    CHECK_EQ(e.reports.count("/api/reports/debts"), 0);
    e.reports.set("/api/reports/debts", {{"error", "boom"}}, 500);
    CHECK(e.unavailable("list_debts", json::object()));
}

TEST(capital_wrong_argument_types_are_invalid_params) {
    Env e;
    CHECK_THROWS(e.call("list_debts", {{"include_zero", "yes"}}));
    CHECK_THROWS(e.call("list_counterparties", {{"include_archived", 1}}));
    CHECK_THROWS(e.call("net_worth", {{"user_id", "x"}}));
}

// ---------------------------------------------------------------------------
// net_worth и net_worth_history (задача 5).

TEST(capital_net_worth) {
    Env e;
    // wallet-report отдаёт with_debts_eq без активов (1000 + 500 − 200); MCP пересчитывает с активами
    json body = net_worth_fields("1000", "90000", "91000", "500", "200", "1300");
    body["accounts"] = json::array();
    e.reports.set("/api/reports/balance", body);
    json r = e.ok("net_worth", json::object());
    CHECK(contains(e.reports.last("/api/reports/balance"), "date=2026-11-01")); // конец сегодняшнего дня
    CHECK_EQ(r["date"], "2026-10-31");
    CHECK_EQ(r["liquid"], "1000.00");
    CHECK_EQ(r["assets"], "90000.00");
    CHECK_EQ(r["net_worth"], "91000.00");
    CHECK_EQ(r["receivable"], "500.00");
    CHECK_EQ(r["payable"], "200.00");
    CHECK_EQ(r["with_debts"], "91300.00");
    CHECK_EQ(r["incomplete"], false);
    CHECK_EQ(r["assets_incomplete"], false);
    CHECK_EQ(r["debts_incomplete"], false);
    CHECK(contains(r["hint"].get<std::string>(), "долги"));
}

TEST(capital_net_worth_date_and_incomplete) {
    Env e;
    json body = net_worth_fields("1000", "90000", "91000", "500", "200", "91300", true);
    e.reports.set("/api/reports/balance", body);
    json r = e.ok("net_worth", {{"date", "2026-09-30"}, {"currency", "EUR"}});
    CHECK(contains(e.reports.last("/api/reports/balance"), "date=2026-10-01"));
    CHECK(contains(e.reports.last("/api/reports/balance"), "eq_currency=EUR"));
    CHECK_EQ(r["date"], "2026-09-30");
    CHECK_EQ(r["debts_incomplete"], true);
    CHECK(contains(e.error("net_worth", {{"date", "2026-04-31"}}), "Дата date"));
}

TEST(capital_net_worth_old_report) {
    Env e;
    // Старый wallet-report: в /balance нет капитала и долгов.
    e.reports.set("/api/reports/balance",
                  {{"accounts", json::array()}, {"total_eq", "1000"}, {"incomplete", false}, {"eq_currency_uuid", "c-RUB"}});
    CHECK(e.unavailable("net_worth", json::object()));
}

static json series_body() {
    json b1 = net_worth_fields("1000", "90000", "91000", "500", "200", "1300");
    b1["bucket_start"] = "2026-01-01";
    b1["bucket_end"] = "2026-01-31";
    json b2 = net_worth_fields("1200", "90000", "91200", "500", "100", "1600");
    b2["bucket_start"] = "2026-02-01";
    b2["bucket_end"] = "2026-02-28";
    return {{"buckets", {b1, b2}}, {"eq_currency_uuid", "c-RUB"}};
}

TEST(capital_net_worth_history) {
    Env e;
    e.reports.set("/api/reports/balance-series", series_body());
    json r = e.ok("net_worth_history", {{"from", "2026-01-01"}, {"to", "2026-02-28"}, {"step", "month"}});
    const std::string q = e.reports.last("/api/reports/balance-series");
    CHECK(contains(q, "step=month"));
    CHECK(contains(q, "from=2026-01-01"));
    CHECK(!contains(q, "accounts="));
    CHECK_EQ(r["step"], "month");
    CHECK_EQ(r["period"], (json{{"from", "2026-01-01"}, {"to", "2026-02-28"}}));
    REQUIRE(r["buckets"].size() == 2u);
    CHECK_EQ(r["buckets"][0]["bucket_start"], "2026-01-01");
    CHECK_EQ(r["buckets"][0]["bucket_end"], "2026-01-31");
    CHECK_EQ(r["buckets"][0]["net_worth"], "91000.00");
    CHECK_EQ(r["buckets"][1]["net_worth"], "91200.00");
    CHECK_EQ(r["buckets"][1]["with_debts"], "91600.00");
}

TEST(capital_net_worth_history_year_and_limits) {
    Env e;
    e.reports.set("/api/reports/balance-series", series_body());
    e.ok("net_worth_history", {{"from", "2022-01-01"}, {"to", "2026-12-31"}, {"step", "year"}});
    CHECK(contains(e.reports.last("/api/reports/balance-series"), "step=year"));
    // 60 месяцев — можно, 61 — нет; wallet-report не вызывается.
    e.ok("net_worth_history", {{"from", "2022-01-01"}, {"to", "2026-12-31"}, {"step", "month"}});
    const int before = e.reports.count("/api/reports/balance-series");
    CHECK(contains(e.error("net_worth_history", {{"from", "2021-12-01"}, {"to", "2026-12-31"}, {"step", "month"}}),
                   "Период слишком длинный"));
    CHECK_EQ(e.reports.count("/api/reports/balance-series"), before);
    // 10 лет по месяцам.
    CHECK(contains(e.error("net_worth_history", {{"from", "2016-01-01"}, {"to", "2026-12-31"}, {"step", "month"}}),
                   "step year"));
}

TEST(capital_net_worth_history_invalid) {
    Env e;
    CHECK_THROWS(e.call("net_worth_history", {{"from", "2026-01-01"}, {"to", "2026-02-28"}, {"step", "day"}}));
    CHECK_THROWS(e.call("net_worth_history", {{"from", "2026-01-01"}, {"to", "2026-02-28"}, {"step", "week"}}));
    CHECK_THROWS(e.call("net_worth_history", {{"from", "2026-01-01"}, {"to", "2026-02-28"}}));
    CHECK(contains(e.error("net_worth_history", {{"from", "2026-03-01"}, {"to", "2026-02-28"}, {"step", "month"}}),
                   "Период неверен"));
    CHECK_EQ(e.reports.count("/api/reports/balance-series"), 0);
}

TEST(capital_net_worth_history_old_report) {
    Env e;
    json old = {{"buckets", {{{"bucket_start", "2026-01-01"}, {"bucket_end", "2026-01-31"}, {"total_eq", "1000"},
                              {"incomplete", false}}}},
                {"eq_currency_uuid", "c-RUB"}};
    e.reports.set("/api/reports/balance-series", old);
    CHECK(e.unavailable("net_worth_history", {{"from", "2026-01-01"}, {"to", "2026-01-31"}, {"step", "month"}}));
}

// ---------------------------------------------------------------------------
// search_operations: долги (задача 6).

static json debt_operations(const char* total) {
    json op = {{"uuid", "o-1"},         {"date", "2026-10-05T10:00:00"}, {"kind", "debt"},
               {"amount", "700"},       {"symbol", "RUB"},               {"precision", 2},
               {"from_uuid", "w-cash"}, {"from_name", "Наличные"},       {"to_uuid", "w-debt-ivan"},
               {"to_name", "Заём Ивану"}, {"counterparty_uuid", "cp-ivan"}, {"comment", "в долг на ремонт"}};
    return {{"operations", {op}},
            {"incomplete", false},
            {"has_more", false},
            {"total_eq", total},
            {"total_count", 1},
            {"total_incomplete", false},
            {"eq_currency_uuid", "c-RUB"}};
}

TEST(capital_search_kind_debt) {
    Env e;
    e.reports.set("/api/reports/operations", debt_operations("700"));
    json r = e.ok("search_operations", {{"kind", "debt"}});
    CHECK(contains(e.reports.last("/api/reports/operations"), "kind=debt"));
    CHECK_EQ(r["kind"], "debt");
    REQUIRE(r["operations"].size() == 1u);
    const json& op = r["operations"][0];
    CHECK_EQ(op["kind"], "debt");
    CHECK_EQ(op["from"], "Наличные");
    CHECK_EQ(op["to"], "Заём Ивану");
    CHECK_EQ(op["counterparty"], "Иван");
    CHECK_EQ(op["currency"], "RUB");
    CHECK_EQ(op["amount"], "700.00");
    CHECK_EQ(r["total"], "700.00");
}

TEST(capital_search_debt_total_is_unsigned) {
    Env e;
    e.reports.set("/api/reports/operations", debt_operations("-700"));
    CHECK_EQ(e.ok("search_operations", {{"kind", "debt"}})["total"], "700.00");
    // У расходов знак не трогаем: его определяет wallet-report.
    e.reports.set("/api/reports/operations", debt_operations("-700"));
    CHECK_EQ(e.ok("search_operations", {{"kind", "income"}})["total"], "-700.00");
}

TEST(capital_search_by_counterparty) {
    Env e;
    e.reports.set("/api/reports/operations", debt_operations("700"));
    json r = e.ok("search_operations", {{"kind", "debt"}, {"counterparty", "Иван"}});
    const std::string q = e.reports.last("/api/reports/operations");
    CHECK(contains(q, "kind=debt"));
    CHECK(contains(q, "wallet_uuid=w-debt-ivan"));
    CHECK_EQ(r["count"], 1);
    CHECK_EQ(r["operations"][0]["counterparty"], "Иван");
    // Подсказки «такие же операции в других кошельках» к контрагенту не относятся.
    CHECK(!r.contains("outside_wallets"));
}

TEST(capital_search_by_counterparty_with_archived_debt_wallet) {
    // Закрытый долг: кошелёк архивный, операции остались. Раньше такой контрагент давал «операций нет».
    Env e;
    json accounts = capital_accounts();
    json closed = cap_wallet("w-debt-igor", "Заём Игорю", "EUR", nullptr, "cp-igor");
    closed["is_archived"] = true;
    accounts["accounts"].push_back(closed);
    e.reports.set("/api/reports/accounts", accounts);
    e.reports.set("/api/reports/operations", debt_operations("700"));
    json r = e.ok("search_operations", {{"kind", "debt"}, {"counterparty", "Игорь"}});
    CHECK(contains(e.reports.last("/api/reports/accounts"), "include_archived=true"));
    CHECK(contains(e.reports.last("/api/reports/operations"), "wallet_uuid=w-debt-igor"));
    CHECK_EQ(r["count"], 1);
    // Архивный кошелёк не попадает в имена кошельков для обычных трат.
    CHECK(contains(e.error("search_operations", {{"wallets", {"Заём Игорю"}}}), "не найдено"));
}

TEST(capital_search_counterparty_empty_result_has_no_outside_hint) {
    Env e;
    json empty = debt_operations("0");
    empty["operations"] = json::array();
    empty["total_count"] = 0;
    e.reports.set("/api/reports/operations", empty);
    json r = e.ok("search_operations", {{"kind", "debt"}, {"counterparty", "Иван"}});
    CHECK_EQ(r["count"], 0);
    CHECK(!r.contains("outside_wallets"));
    CHECK_EQ(e.reports.count("/api/reports/operations"), 1);
}

TEST(capital_search_counterparty_and_wallets_conflict) {
    Env e;
    e.reports.set("/api/reports/operations", debt_operations("700"));
    CHECK_EQ(e.error("search_operations", {{"counterparty", "Иван"}, {"wallets", {"Наличные"}}}),
             "Задайте wallets или counterparty, не оба.");
    CHECK_EQ(e.reports.count("/api/reports/operations"), 0);
}

TEST(capital_search_counterparty_without_debt_wallets) {
    Env e;
    json r = e.ok("search_operations", {{"kind", "debt"}, {"counterparty", "Игорь"}});
    CHECK_EQ(r["count"], 0);
    CHECK_EQ(r["operations"].size(), 0u);
    CHECK_EQ(r["has_more"], false);
    CHECK_EQ(r["total"], "0.00");
    CHECK_EQ(e.reports.count("/api/reports/operations"), 0);
}

TEST(capital_search_counterparty_names) {
    Env e;
    e.reports.set("/api/reports/operations", debt_operations("700"));
    CHECK(contains(e.error("search_operations", {{"counterparty", "Сергей"}}), "\"Сергей\" не найдено. Есть: Иван"));
    CHECK(contains(e.error("search_operations", {{"counterparty", "и"}}), "подходит к нескольким"));
    // "*" — как будто не передан: обычный поиск расходов.
    e.ok("search_operations", {{"counterparty", "*"}, {"wallets", {"Наличные"}}});
    CHECK(!contains(e.reports.last("/api/reports/operations"), "w-debt"));
    CHECK(contains(e.reports.last("/api/reports/operations"), "kind=expense"));
}

TEST(capital_search_unknown_kind_still_invalid) {
    Env e;
    CHECK_THROWS(e.call("search_operations", {{"kind", "loan"}}));
}
