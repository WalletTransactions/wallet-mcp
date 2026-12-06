#include "directory.hpp"

namespace directory {

std::optional<Currencies> parse_currencies(const nlohmann::json& body) {
    if (!body.is_object() || !body.contains("currencies") || !body["currencies"].is_array()) return std::nullopt;
    Currencies out;
    for (const auto& c : body["currencies"]) {
        if (!c.is_object() || !c.contains("iso_code") || !c["iso_code"].is_string()) continue;
        Currency cur;
        cur.iso_code = c["iso_code"].get<std::string>();
        if (c.contains("precision") && c["precision"].is_number_integer()) cur.precision = c["precision"].get<int>();
        if (c.contains("show_in_equivalent") && c["show_in_equivalent"].is_boolean()) {
            cur.show_in_equivalent = c["show_in_equivalent"].get<bool>();
        }
        out.list.push_back(std::move(cur));
    }
    // null, пустая строка или нет поля (wallet-report до user-eq-currency) —
    // валюта не выбрана.
    if (body.contains("preferred_eq_currency") && body["preferred_eq_currency"].is_string()) {
        std::string iso = body["preferred_eq_currency"].get<std::string>();
        if (!iso.empty()) out.preferred_eq_currency = std::move(iso);
    }
    return out;
}

Extras parse_extras(const nlohmann::json& body) {
    Extras out;
    if (!body.is_object() || !body.contains("accounts") || !body["accounts"].is_array()) return out;
    for (const auto& a : body["accounts"]) {
        if (!a.is_object() || a.value("kind", "") != "wallet") continue;
        if (!a.contains("uuid") || !a["uuid"].is_string()) continue;
        const bool archived = a.value("is_archived", false);
        const std::string uuid = a["uuid"].get<std::string>();
        std::string name = a.contains("name") && a["name"].is_string() ? a["name"].get<std::string>() : "";
        if (a.contains("counterparty_uuid") && a["counterparty_uuid"].is_string() &&
            !a["counterparty_uuid"].get<std::string>().empty()) {
            std::string iso = a.contains("iso_code") && a["iso_code"].is_string() ? a["iso_code"].get<std::string>() : "";
            out.debt_wallets.push_back(
                {uuid, std::move(name), a["counterparty_uuid"].get<std::string>(), std::move(iso)});
            continue;
        }
        if (archived) continue; // архивные активы не нужны, архивные долговые — выше
        if (a.contains("asset_type") && a["asset_type"].is_number_integer()) {
            out.asset_type[uuid] = a["asset_type"].get<int>();
        }
    }
    return out;
}

std::optional<std::vector<Counterparty>> parse_counterparties(const nlohmann::json& body) {
    if (!body.is_object() || !body.contains("counterparties") || !body["counterparties"].is_array()) {
        return std::nullopt;
    }
    std::vector<Counterparty> out;
    for (const auto& c : body["counterparties"]) {
        if (!c.is_object() || !c.contains("uuid") || !c["uuid"].is_string() || !c.contains("name") ||
            !c["name"].is_string()) {
            continue;
        }
        Counterparty cp;
        cp.uuid = c["uuid"].get<std::string>();
        cp.name = c["name"].get<std::string>();
        if (c.contains("comment") && c["comment"].is_string()) cp.comment = c["comment"].get<std::string>();
        cp.is_archived = c.value("is_archived", false);
        out.push_back(std::move(cp));
    }
    return out;
}

Cache::Cache(mcpaccess::Clock clock) : clock_(std::move(clock)) {}

std::optional<Extras> Cache::extras(const std::string& key) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = extras_.find(key);
    if (it == extras_.end() || clock_() >= it->second.until) return std::nullopt;
    return it->second.value;
}

void Cache::put_extras(const std::string& key, Extras e) {
    std::lock_guard<std::mutex> lock(mu_);
    extras_[key] = {std::move(e), clock_() + kTtl};
}

std::optional<std::vector<Counterparty>> Cache::counterparties(const std::string& key) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = counterparties_.find(key);
    if (it == counterparties_.end() || clock_() >= it->second.until) return std::nullopt;
    return it->second.value;
}

void Cache::put_counterparties(const std::string& key, std::vector<Counterparty> c) {
    std::lock_guard<std::mutex> lock(mu_);
    counterparties_[key] = {std::move(c), clock_() + kTtl};
}

void Cache::drop_counterparties(const std::string& key) {
    std::lock_guard<std::mutex> lock(mu_);
    counterparties_.erase(key);
}

std::optional<resolver::Accounts> Cache::accounts(const std::string& key) {
    std::lock_guard<std::mutex> lock(mu_);
    auto now = clock_();
    if (++calls_ % 100 == 0) sweep_locked(now);
    auto it = accounts_.find(key);
    if (it == accounts_.end() || now >= it->second.until) return std::nullopt;
    return it->second.value;
}

void Cache::put_accounts(const std::string& key, resolver::Accounts a) {
    std::lock_guard<std::mutex> lock(mu_);
    accounts_[key] = {std::move(a), clock_() + kTtl};
}

std::optional<Currencies> Cache::currencies(const std::string& key) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = currencies_.find(key);
    if (it == currencies_.end() || clock_() >= it->second.until) return std::nullopt;
    return it->second.value;
}

void Cache::put_currencies(const std::string& key, Currencies c) {
    std::lock_guard<std::mutex> lock(mu_);
    currencies_[key] = {std::move(c), clock_() + kTtl};
}

void Cache::drop_accounts(const std::string& key) {
    std::lock_guard<std::mutex> lock(mu_);
    accounts_.erase(key);
    extras_.erase(key);
}

void Cache::sweep_locked(std::chrono::steady_clock::time_point now) {
    for (auto it = accounts_.begin(); it != accounts_.end();) {
        it = now >= it->second.until ? accounts_.erase(it) : std::next(it);
    }
    for (auto it = extras_.begin(); it != extras_.end();) {
        it = now >= it->second.until ? extras_.erase(it) : std::next(it);
    }
    for (auto it = counterparties_.begin(); it != counterparties_.end();) {
        it = now >= it->second.until ? counterparties_.erase(it) : std::next(it);
    }
    for (auto it = currencies_.begin(); it != currencies_.end();) {
        it = now >= it->second.until ? currencies_.erase(it) : std::next(it);
    }
}

} // namespace directory
