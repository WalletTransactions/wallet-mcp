#include "decimal.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <limits>
#include <random>
#include <vector>

namespace {

decimal::Decimal d(const char* s) {
    auto v = decimal::parse(s);
    REQUIRE(v.has_value());
    return *v;
}

} // namespace

TEST(decimal_kopecks_sum_exactly) {
    auto sum = decimal::add(decimal::add(d("0.10"), d("0.20")), d("1999.99"));
    CHECK_EQ(decimal::to_string(sum), "2000.29");
    CHECK_EQ(decimal::format(sum, 2), "2000.29");
    // Как у double — ровно 0.3, без хвоста.
    CHECK_EQ(decimal::to_string(decimal::add(d("0.1"), d("0.2"))), "0.3");
}

TEST(decimal_digits_follow_max_of_terms) {
    CHECK_EQ(decimal::to_string(decimal::add(d("5"), d("7"))), "12");
    CHECK_EQ(decimal::to_string(decimal::add(d("5"), d("0.125"))), "5.125");
    CHECK_EQ(decimal::to_string(d("0.12345678")), "0.12345678");
}

TEST(decimal_negative) {
    CHECK_EQ(decimal::to_string(decimal::sub(d("100.00"), d("250.50"))), "-150.50");
    CHECK_EQ(decimal::to_string(decimal::add(d("-1.5"), d("1.5"))), "0.0");
    CHECK_EQ(decimal::format(d("-0.004"), 2), "0.00"); // без «-0.00»
    CHECK_EQ(decimal::format(d("-2.345"), 2), "-2.35");
}

TEST(decimal_twelve_integer_digits) {
    auto sum = decimal::add(d("999999999999.99"), d("0.01"));
    CHECK_EQ(decimal::to_string(sum), "1000000000000.00");
    // numeric(20,8): 12 знаков целой части + 8 дробной.
    CHECK_EQ(decimal::to_string(decimal::add(d("123456789012.12345678"), d("0.00000001"))), "123456789012.12345679");
}

TEST(decimal_rejects_garbage) {
    for (const char* bad : {"", "-", "+1", "1.", ".5", "1e3", " 1", "1 ", "1,5", "abc", "1.123456789", "--1", "0x10",
                            "12345678901234567890123456789"}) {
        if (decimal::parse(bad).has_value()) {
            ::testing::report_failure(std::string("parse должен отказать: \"") + bad + "\"", __FILE__, __LINE__);
        }
    }
    CHECK_EQ(decimal::format_string("n/a", 2), "n/a");
}

TEST(decimal_format_rounds_half_away_from_zero) {
    CHECK_EQ(decimal::format(d("1.005"), 2), "1.01");
    CHECK_EQ(decimal::format(d("1.004999"), 2), "1.00");
    CHECK_EQ(decimal::format(d("32000"), 2), "32000.00");
    CHECK_EQ(decimal::format(d("12.5"), 0), "13");
    CHECK_EQ(decimal::format_string("0", 2), "0.00");
}

TEST(decimal_div_rounds_half_away_from_zero) {
    CHECK_EQ(decimal::div(d("1304.09"), d("24.00"), 2).value_or("null"), "54.34");
    CHECK_EQ(decimal::div(d("27850.00"), d("9.00"), 2).value_or("null"), "3094.44");
    CHECK_EQ(decimal::div(d("5733.00"), d("3.00"), 2).value_or("null"), "1911.00");
    CHECK_EQ(decimal::div(d("300.00"), d("0.50"), 2).value_or("null"), "600.00");
    CHECK_EQ(decimal::div(d("-1"), d("3"), 2).value_or("null"), "-0.33");
    CHECK_EQ(decimal::div(d("1"), d("8"), 2).value_or("null"), "0.13");   // 0.125 — вверх
    CHECK_EQ(decimal::div(d("-1"), d("8"), 2).value_or("null"), "-0.13"); // от нуля
    CHECK_EQ(decimal::div(d("-0.001"), d("1"), 2).value_or("null"), "0.00"); // без «-0.00»
    CHECK_EQ(decimal::div(d("100"), d("3"), 0).value_or("null"), "33");
    CHECK_EQ(decimal::div(d("0"), d("24.00"), 2).value_or("null"), "0.00");
}

TEST(decimal_div_by_zero_and_overflow) {
    CHECK(!decimal::div(d("1304.09"), d("0.00"), 2).has_value());
    CHECK(!decimal::div(d("0"), d("0"), 2).has_value());
    // 28 цифр целой части × 10^8 — не влезает в __int128 после умножения.
    CHECK(!decimal::div(d("9999999999999999999999999999"), d("1"), 8).has_value());
    CHECK_EQ(decimal::div(d("999999999999.99"), d("0.01"), 2).value_or("null"), "99999999999999.00");
}

#ifdef __SIZEOF_INT128__
// Запасной тип для 32-битного ARM сверяется со встроенным __int128 на x86:
// границы и случайные числа разной длины.
TEST(decimal_int128_matches_builtin) {
    using decimal::Int128;
    auto wrap = [](__int128 v) {
        return Int128::from_parts(static_cast<std::uint64_t>(static_cast<unsigned __int128>(v) >> 64),
                                  static_cast<std::uint64_t>(v));
    };
    std::mt19937_64 rng(42);
    const __int128 max = std::numeric_limits<__int128>::max();
    std::vector<__int128> values{0, 1, -1, 10, -10, max, -max, static_cast<__int128>(1) << 64, -(static_cast<__int128>(1) << 64)};
    for (int i = 0; i < 400; ++i) {
        auto raw = (static_cast<unsigned __int128>(rng()) << 64) | rng();
        auto v = static_cast<__int128>(raw >> (1 + rng() % 127));
        values.push_back(rng() % 2 ? v : -v);
    }
    int bad = 0;
    for (__int128 a : values) {
        for (__int128 b : values) {
            const Int128 x = wrap(a), y = wrap(b);
            // Сложение и умножение сверяются по модулю 2^128: у __int128 переполнение — UB.
            const auto ua = static_cast<unsigned __int128>(a), ub = static_cast<unsigned __int128>(b);
            bad += x + y != wrap(static_cast<__int128>(ua + ub));
            bad += x - y != wrap(static_cast<__int128>(ua - ub));
            bad += x * y != wrap(static_cast<__int128>(ua * ub));
            bad += (x < y) != (a < b);
            bad += (x == y) != (a == b);
            if (b != 0) {
                bad += x / y != wrap(a / b);
                bad += x % y != wrap(a % b);
            }
        }
    }
    CHECK_EQ(bad, 0);
}
#endif
