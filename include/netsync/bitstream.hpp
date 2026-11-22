#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace netsync {

// MSB-first bit writer. All multi-bit values are written most-significant bit
// first and values are packed continuously across byte boundaries.
class BitWriter {
  public:
    explicit BitWriter(size_t reserve_bytes = 256);

    void write_bits(uint32_t value, int count);
    void write_bool(bool value);
    void write_signed(int32_t value, int count);
    void write_varint(uint64_t value);
    void write_float(float value, float lo, float hi, int bits);
    void write_bytes(const void* data, size_t byte_count);
    void align();

    void reset();
    size_t bits_written() const { return bit_pos_; }
    size_t bytes_written() const { return (bit_pos_ + 7) / 8; }
    bool ok() const { return ok_; }
    void set_error() { ok_ = false; }

    const std::vector<uint8_t>& data() const { return data_; }
    std::vector<uint8_t>& data() { return data_; }

  private:
    void ensure(size_t bytes);

    std::vector<uint8_t> data_;
    size_t bit_pos_ = 0;
    bool ok_ = true;
};

// Bounds-checked, MSB-first bit reader. Any overrun sets the error flag and
// yields zeroes; it never reads out of bounds.
class BitReader {
  public:
    BitReader(const uint8_t* data, size_t size);
    explicit BitReader(std::span<const uint8_t> data);

    uint32_t read_bits(int count);
    bool read_bool();
    int32_t read_signed(int count);
    uint64_t read_varint();
    float read_float(float lo, float hi, int bits);
    bool read_bytes(void* out, size_t byte_count);
    void align();

    size_t bits_read() const { return bit_pos_; }
    size_t bits_remaining() const { return bit_pos_ < total_bits_ ? total_bits_ - bit_pos_ : 0; }
    bool ok() const { return ok_; }
    bool error() const { return !ok_; }
    void set_error() { ok_ = false; }
    size_t size() const { return data_.size(); }

  private:
    std::span<const uint8_t> data_;
    size_t bit_pos_ = 0;
    size_t total_bits_ = 0;
    bool ok_ = true;
};

} // namespace netsync
