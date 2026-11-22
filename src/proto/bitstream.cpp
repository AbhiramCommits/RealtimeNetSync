#include "netsync/bitstream.hpp"

#include <algorithm>
#include <cmath>

namespace netsync {

BitWriter::BitWriter(size_t reserve_bytes) { data_.reserve(reserve_bytes); }

void BitWriter::ensure(size_t bytes) {
    if (data_.size() < bytes) {
        data_.resize(bytes, 0);
    }
}

void BitWriter::write_bits(uint32_t value, int count) {
    if (count < 0 || count > 32) {
        ok_ = false;
        return;
    }
    if (count == 0) {
        return;
    }
    const size_t end_bit = bit_pos_ + static_cast<size_t>(count);
    ensure((end_bit + 7) / 8);
    for (int i = count - 1; i >= 0; --i) {
        const uint32_t bit = (value >> i) & 1u;
        if (bit != 0) {
            const size_t byte_index = bit_pos_ / 8;
            const size_t bit_index = 7 - (bit_pos_ % 8);
            data_[byte_index] |= static_cast<uint8_t>(1u << bit_index);
        }
        ++bit_pos_;
    }
}

void BitWriter::write_bool(bool value) { write_bits(value ? 1u : 0u, 1); }

void BitWriter::write_signed(int32_t value, int count) {
    if (count < 1 || count > 32) {
        ok_ = false;
        return;
    }
    const uint32_t mask = count == 32 ? 0xFFFFFFFFu : ((1u << count) - 1u);
    write_bits(static_cast<uint32_t>(value) & mask, count);
}

void BitWriter::write_varint(uint64_t value) {
    while (value >= 0x80u) {
        write_bits(static_cast<uint32_t>(value & 0x7Fu) | 0x80u, 8);
        value >>= 7;
    }
    write_bits(static_cast<uint32_t>(value), 8);
}

void BitWriter::write_float(float value, float lo, float hi, int bits) {
    if (bits < 1 || bits > 32 || hi <= lo) {
        ok_ = false;
        return;
    }
    const float clamped = std::min(std::max(value, lo), hi);
    const float normalized = (clamped - lo) / (hi - lo);
    const uint32_t max_quant = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
    const float scaled = normalized * static_cast<float>(max_quant);
    uint32_t quant = static_cast<uint32_t>(scaled + 0.5f);
    if (quant > max_quant) {
        quant = max_quant;
    }
    write_bits(quant, bits);
}

void BitWriter::write_bytes(const void* data, size_t byte_count) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < byte_count; ++i) {
        write_bits(bytes[i], 8);
    }
}

void BitWriter::align() {
    const size_t remainder = bit_pos_ % 8;
    if (remainder != 0) {
        write_bits(0, static_cast<int>(8 - remainder));
    }
}

void BitWriter::reset() {
    data_.clear();
    bit_pos_ = 0;
    ok_ = true;
}

BitReader::BitReader(const uint8_t* data, size_t size) : data_(data, size), total_bits_(size * 8) {}

BitReader::BitReader(std::span<const uint8_t> data) : data_(data), total_bits_(data.size() * 8) {}

uint32_t BitReader::read_bits(int count) {
    if (count < 0 || count > 32) {
        ok_ = false;
        return 0;
    }
    if (count == 0) {
        return 0;
    }
    if (bit_pos_ + static_cast<size_t>(count) > total_bits_) {
        ok_ = false;
        return 0;
    }
    uint32_t value = 0;
    for (int i = 0; i < count; ++i) {
        const size_t byte_index = bit_pos_ / 8;
        const size_t bit_index = 7 - (bit_pos_ % 8);
        const uint32_t bit = (data_[byte_index] >> bit_index) & 1u;
        value = (value << 1) | bit;
        ++bit_pos_;
    }
    return value;
}

bool BitReader::read_bool() { return read_bits(1) != 0; }

int32_t BitReader::read_signed(int count) {
    if (count < 1 || count > 32) {
        ok_ = false;
        return 0;
    }
    const uint32_t raw = read_bits(count);
    if (!ok_) {
        return 0;
    }
    if (count == 32) {
        return static_cast<int32_t>(raw);
    }
    const uint32_t sign_bit = 1u << (count - 1);
    if ((raw & sign_bit) != 0) {
        return static_cast<int32_t>(raw | ~((1u << count) - 1u));
    }
    return static_cast<int32_t>(raw);
}

uint64_t BitReader::read_varint() {
    uint64_t value = 0;
    int shift = 0;
    for (int i = 0; i < 10; ++i) {
        const uint32_t byte = read_bits(8);
        if (!ok_) {
            return 0;
        }
        value |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0) {
            return value;
        }
        shift += 7;
    }
    ok_ = false;
    return 0;
}

float BitReader::read_float(float lo, float hi, int bits) {
    if (bits < 1 || bits > 32 || hi <= lo) {
        ok_ = false;
        return lo;
    }
    const uint32_t quant = read_bits(bits);
    if (!ok_) {
        return lo;
    }
    const uint32_t max_quant = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u);
    const float normalized = static_cast<float>(quant) / static_cast<float>(max_quant);
    return lo + normalized * (hi - lo);
}

bool BitReader::read_bytes(void* out, size_t byte_count) {
    auto* bytes = static_cast<uint8_t*>(out);
    if (bit_pos_ + byte_count * 8 > total_bits_) {
        ok_ = false;
        return false;
    }
    for (size_t i = 0; i < byte_count; ++i) {
        bytes[i] = static_cast<uint8_t>(read_bits(8));
    }
    return ok_;
}

void BitReader::align() {
    const size_t remainder = bit_pos_ % 8;
    if (remainder != 0) {
        if (bit_pos_ + (8 - remainder) > total_bits_) {
            ok_ = false;
            bit_pos_ = total_bits_;
            return;
        }
        bit_pos_ += 8 - remainder;
    }
}

} // namespace netsync
