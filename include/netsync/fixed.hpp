#pragma once

#include <cstdint>

namespace netsync {

// 16.16 fixed-point scalar. Every operation is integer-only so that the
// simulation produces bit-identical results on every platform and compiler.
class Fixed {
  public:
    static constexpr int kFracBits = 16;
    static constexpr int32_t kOne = int32_t(1) << kFracBits;
    static constexpr int32_t kHalf = kOne / 2;

    constexpr Fixed() = default;
    constexpr explicit Fixed(int32_t raw) : raw_(raw) {}

    static constexpr Fixed from_raw(int32_t raw) { return Fixed(raw); }

    static constexpr Fixed from_int(int32_t value) {
        return Fixed(static_cast<int32_t>(static_cast<int64_t>(value) * kOne));
    }

    // Only used at the boundary between the outside world (JSON/UI/config) and
    // the deterministic core. Never used inside the simulation itself.
    static constexpr Fixed from_float(float value) {
        constexpr float kScale = 65536.0f;
        float scaled = value * kScale;
        int64_t rounded = scaled >= 0.0f ? static_cast<int64_t>(scaled + 0.5f)
                                         : static_cast<int64_t>(scaled - 0.5f);
        if (rounded > INT32_MAX) {
            rounded = INT32_MAX;
        }
        if (rounded < INT32_MIN) {
            rounded = INT32_MIN;
        }
        return Fixed(static_cast<int32_t>(rounded));
    }

    constexpr float to_float() const { return static_cast<float>(raw_) / 65536.0f; }
    constexpr int32_t raw() const { return raw_; }

    constexpr Fixed operator+(Fixed other) const { return Fixed(raw_ + other.raw_); }
    constexpr Fixed operator-(Fixed other) const { return Fixed(raw_ - other.raw_); }
    constexpr Fixed operator-() const { return Fixed(-raw_); }
    constexpr Fixed operator*(Fixed other) const {
        int64_t product = static_cast<int64_t>(raw_) * other.raw_;
        // Round to nearest instead of truncating toward zero.
        product += product >= 0 ? kHalf : -kHalf;
        return Fixed(static_cast<int32_t>(product / kOne));
    }
    constexpr Fixed operator/(Fixed other) const {
        if (other.raw_ == 0) {
            return Fixed(0);
        }
        return Fixed(static_cast<int32_t>((static_cast<int64_t>(raw_) << kFracBits) / other.raw_));
    }

    constexpr Fixed& operator+=(Fixed other) {
        raw_ += other.raw_;
        return *this;
    }
    constexpr Fixed& operator-=(Fixed other) {
        raw_ -= other.raw_;
        return *this;
    }
    constexpr Fixed& operator*=(Fixed other) {
        *this = *this * other;
        return *this;
    }

    constexpr bool operator==(Fixed other) const { return raw_ == other.raw_; }
    constexpr bool operator!=(Fixed other) const { return raw_ != other.raw_; }
    constexpr bool operator<(Fixed other) const { return raw_ < other.raw_; }
    constexpr bool operator<=(Fixed other) const { return raw_ <= other.raw_; }
    constexpr bool operator>(Fixed other) const { return raw_ > other.raw_; }
    constexpr bool operator>=(Fixed other) const { return raw_ >= other.raw_; }

    // Integer Newton square root. Deterministic and free of libm.
    static Fixed sqrt(Fixed value) {
        if (value.raw_ <= 0) {
            return Fixed(0);
        }
        const uint64_t n = static_cast<uint64_t>(value.raw_) << kFracBits;
        uint64_t x = n;
        uint64_t y = (x + 1) / 2;
        while (y < x) {
            x = y;
            y = (x + n / x) / 2;
        }
        return Fixed(static_cast<int32_t>(x));
    }

    static constexpr Fixed abs(Fixed value) { return value.raw_ < 0 ? -value : value; }

    static Fixed min(Fixed a, Fixed b) { return a < b ? a : b; }
    static Fixed max(Fixed a, Fixed b) { return a > b ? a : b; }
    static Fixed clamp(Fixed value, Fixed lo, Fixed hi) {
        return value < lo ? lo : (value > hi ? hi : value);
    }

  private:
    int32_t raw_ = 0;
};

inline constexpr Fixed operator""_fx(long double value) {
    return Fixed::from_float(static_cast<float>(value));
}

struct Vec3 {
    Fixed x;
    Fixed y;
    Fixed z;

    constexpr Vec3() = default;
    constexpr Vec3(Fixed x_, Fixed y_, Fixed z_) : x(x_), y(y_), z(z_) {}
    static constexpr Vec3 from_int(int32_t x, int32_t y, int32_t z) {
        return Vec3(Fixed::from_int(x), Fixed::from_int(y), Fixed::from_int(z));
    }

    constexpr Vec3 operator+(const Vec3& other) const {
        return Vec3(x + other.x, y + other.y, z + other.z);
    }
    constexpr Vec3 operator-(const Vec3& other) const {
        return Vec3(x - other.x, y - other.y, z - other.z);
    }
    constexpr Vec3 operator-() const { return Vec3(-x, -y, -z); }
    constexpr Vec3 operator*(Fixed scalar) const {
        return Vec3(x * scalar, y * scalar, z * scalar);
    }
    constexpr Vec3& operator+=(const Vec3& other) {
        x += other.x;
        y += other.y;
        z += other.z;
        return *this;
    }
    constexpr Vec3& operator-=(const Vec3& other) {
        x -= other.x;
        y -= other.y;
        z -= other.z;
        return *this;
    }
    constexpr bool operator==(const Vec3& other) const {
        return x == other.x && y == other.y && z == other.z;
    }
    constexpr bool operator!=(const Vec3& other) const { return !(*this == other); }

    constexpr Vec3 add(const Vec3& other) const { return *this + other; }
    constexpr Vec3 scale(Fixed scalar) const { return *this * scalar; }
    constexpr Fixed length_sq() const { return x * x + y * y + z * z; }
};

} // namespace netsync
