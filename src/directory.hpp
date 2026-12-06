// Справочник пользователя — кошельки и категории (GET /api/reports/accounts)
// и валюты (GET /api/reports/currencies), кеш на 60 с по SHA-256 MCP-токена
// (design D9): почти каждый инструмент сначала разрешает имена или валюту.
#pragma once

#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "access.hpp"
#include "expense/resolver.hpp"

namespace directory {

struct Currency {
    std::string iso_code;
    int precision = 2;
    bool show_in_equivalent = true;
};

// Ответ GET /api/reports/currencies: справочник валют и валюта эквивалента,
// сохранённая пользователем в настройках (change user-eq-currency).
struct Currencies {
    std::vector<Currency> list;
    // ISO-код; nullopt — не выбрана (null) или старый wallet-report без поля.
    std::optional<std::string> preferred_eq_currency;
};

// nullopt — ответ не по контракту.
std::optional<Currencies> parse_currencies(const nlohmann::json& body);

// Долговой кошелёк (counterparty_uuid не null). resolver::parse_accounts
// (wallet-common) такие кошельки отбрасывает — они не для трат, — а
// инструментам долгов они нужны (change add-capital-and-debt-tools, design D1).
struct DebtWallet {
    std::string uuid;
    std::string name;
    std::string counterparty_uuid;
    std::string iso_code; // валюта кошелька; пусто — нет в ответе
};

// То, чего нет в resolver::Accounts, из того же ответа /api/reports/accounts:
// признак актива и долговые кошельки. Активы — только живые; долговые — и
// архивные: у закрытого долга кошелёк архивный, а операции по нему остаются.
struct Extras {
    // uuid кошелька → asset_type (1 — недвижимость, 2 — авто, 3 — прочее).
    // Нет в карте — ликвидный кошелёк.
    std::unordered_map<std::string, int> asset_type;
    std::vector<DebtWallet> debt_wallets;
};

// Не object или нет accounts — пустые Extras (ответ не по контракту ловит
// resolver::parse_accounts). Поля нет (wallet-report до capital-assets/debts) —
// кошелёк ликвидный.
Extras parse_extras(const nlohmann::json& body);

struct Counterparty {
    std::string uuid;
    std::string name;
    std::string comment;
    bool is_archived = false;
};

// Ответ GET /api/reports/counterparties. nullopt — ответ не по контракту.
std::optional<std::vector<Counterparty>> parse_counterparties(const nlohmann::json& body);

class Cache {
public:
    static constexpr std::chrono::seconds kTtl{60};

    explicit Cache(mcpaccess::Clock clock = mcpaccess::steady_clock());

    std::optional<resolver::Accounts> accounts(const std::string& key);
    void put_accounts(const std::string& key, resolver::Accounts a);
    // Extras живут и сбрасываются вместе со справочником счетов.
    std::optional<Extras> extras(const std::string& key);
    void put_extras(const std::string& key, Extras e);
    // Все контрагенты, включая архивных, 60 с.
    std::optional<std::vector<Counterparty>> counterparties(const std::string& key);
    void put_counterparties(const std::string& key, std::vector<Counterparty> c);
    void drop_counterparties(const std::string& key);
    std::optional<Currencies> currencies(const std::string& key);
    void put_currencies(const std::string& key, Currencies c);
    // Имя не нашлось — справочник могли только что поменять в приложении.
    void drop_accounts(const std::string& key);

private:
    template <typename T>
    struct Slot {
        T value;
        std::chrono::steady_clock::time_point until;
    };
    void sweep_locked(std::chrono::steady_clock::time_point now);

    mcpaccess::Clock clock_;
    std::mutex mu_;
    std::unordered_map<std::string, Slot<resolver::Accounts>> accounts_;
    std::unordered_map<std::string, Slot<Extras>> extras_;
    std::unordered_map<std::string, Slot<std::vector<Counterparty>>> counterparties_;
    std::unordered_map<std::string, Slot<Currencies>> currencies_;
    unsigned calls_ = 0;
};

} // namespace directory
