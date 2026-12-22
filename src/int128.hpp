// Знаковое 128-битное целое для платформ без __int128 (32-битный ARM:
// Raspberry Pi 1 B). Только то, что нужно decimal.*; поведение — как у
// __int128: дополнительный код, деление с усечением к нулю.
//
// Запасного int64_t здесь мало: div домножает сумму ещё на 10^precision, и
// при масштабе 10^8 он переполнялся бы на сотнях единиц валюты.
#pragma once

#include <cstdint>
#include <limits>

namespace decimal {

class Int128 {
public:
    constexpr Int128() = default;
    constexpr Int128(long long v) // NOLINT(google-explicit-constructor): как у встроенного типа
        : hi_(v < 0 ? ~std::uint64_t{0} : 0), lo_(static_cast<std::uint64_t>(v)) {}
    constexpr Int128(int v) : Int128(static_cast<long long>(v)) {} // NOLINT(google-explicit-constructor)

    static constexpr Int128 from_parts(std::uint64_t hi, std::uint64_t lo) {
        Int128 r;
        r.hi_ = hi;
        r.lo_ = lo;
        return r;
    }
    static constexpr Int128 max() { return from_parts(~std::uint64_t{0} >> 1, ~std::uint64_t{0}); }

    constexpr std::uint64_t hi() const { return hi_; }
    constexpr std::uint64_t lo() const { return lo_; }
    explicit constexpr operator int() const { return static_cast<int>(lo_); }

    constexpr Int128 operator-() const {
        std::uint64_t lo = ~lo_ + 1;
        return from_parts(~hi_ + (lo == 0 ? 1 : 0), lo);
    }

    friend constexpr Int128 operator+(Int128 a, Int128 b) {
        std::uint64_t lo = a.lo_ + b.lo_;
        return from_parts(a.hi_ + b.hi_ + (lo < a.lo_ ? 1 : 0), lo);
    }
    friend constexpr Int128 operator-(Int128 a, Int128 b) { return a + (-b); }

    friend constexpr Int128 operator*(Int128 a, Int128 b) {
        // Младшие 128 бит произведения; половины по 32 бита не переполняют uint64_t.
        constexpr std::uint64_t mask = 0xffffffffU;
        std::uint64_t a0 = a.lo_ & mask, a1 = a.lo_ >> 32, b0 = b.lo_ & mask, b1 = b.lo_ >> 32;
        std::uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
        std::uint64_t mid = (p00 >> 32) + (p01 & mask) + (p10 & mask);
        std::uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
        return from_parts(hi + a.hi_ * b.lo_ + a.lo_ * b.hi_, (mid << 32) | (p00 & mask));
    }

    friend constexpr Int128 operator/(Int128 a, Int128 b) {
        Int128 rem;
        return divmod(a, b, rem);
    }
    friend constexpr Int128 operator%(Int128 a, Int128 b) {
        Int128 rem;
        divmod(a, b, rem);
        return rem;
    }

    Int128& operator*=(Int128 o) { return *this = *this * o; }
    Int128& operator/=(Int128 o) { return *this = *this / o; }
    Int128& operator++() { return *this = *this + 1; }

    friend constexpr bool operator==(Int128 a, Int128 b) { return a.hi_ == b.hi_ && a.lo_ == b.lo_; }
    friend constexpr bool operator!=(Int128 a, Int128 b) { return !(a == b); }
    friend constexpr bool operator<(Int128 a, Int128 b) {
        // Инверсия знакового бита сводит знаковое сравнение к беззнаковому.
        constexpr std::uint64_t sign = std::uint64_t{1} << 63;
        return a.hi_ != b.hi_ ? (a.hi_ ^ sign) < (b.hi_ ^ sign) : a.lo_ < b.lo_;
    }
    friend constexpr bool operator>(Int128 a, Int128 b) { return b < a; }
    friend constexpr bool operator<=(Int128 a, Int128 b) { return !(b < a); }
    friend constexpr bool operator>=(Int128 a, Int128 b) { return !(a < b); }

private:
    // Частное; остаток — в rem. Столбиком по битам: 128 шагов, для сумм этого
    // достаточно. Делитель 0 исключает вызывающий (decimal::div).
    static constexpr Int128 divmod(Int128 a, Int128 b, Int128& rem) {
        const bool neg_a = a < 0;
        const bool neg_b = b < 0;
        const Int128 n = neg_a ? -a : a;
        const Int128 d = neg_b ? -b : b;
        Int128 q;
        Int128 r;
        for (int i = 127; i >= 0; --i) {
            const std::uint64_t bit = i >= 64 ? (n.hi_ >> (i - 64)) & 1 : (n.lo_ >> i) & 1;
            r = from_parts((r.hi_ << 1) | (r.lo_ >> 63), (r.lo_ << 1) | bit);
            // Сравнение беззнаковое: модуль минимума занимает и знаковый бит.
            if (r.hi_ > d.hi_ || (r.hi_ == d.hi_ && r.lo_ >= d.lo_)) {
                r = r - d;
                if (i >= 64) {
                    q.hi_ |= std::uint64_t{1} << (i - 64);
                } else {
                    q.lo_ |= std::uint64_t{1} << i;
                }
            }
        }
        rem = neg_a ? -r : r;
        return neg_a != neg_b ? -q : q;
    }

    std::uint64_t hi_ = 0;
    std::uint64_t lo_ = 0;
};

// WALLET_MCP_NO_INT128 включает запасной тип принудительно — проверка на x86.
#if defined(__SIZEOF_INT128__) && !defined(WALLET_MCP_NO_INT128)
using Wide = __int128;
constexpr Wide kWideMax = std::numeric_limits<__int128>::max();
#else
using Wide = Int128;
constexpr Wide kWideMax = Int128::max();
#endif

} // namespace decimal
