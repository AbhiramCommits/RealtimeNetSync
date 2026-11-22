#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace netsync {

struct Endpoint {
    uint32_t address = 0; // IPv4 address in host byte order
    uint16_t port = 0;

    constexpr bool operator==(const Endpoint& other) const {
        return address == other.address && port == other.port;
    }
    constexpr bool operator!=(const Endpoint& other) const { return !(*this == other); }
    constexpr bool operator<(const Endpoint& other) const {
        return address != other.address ? address < other.address : port < other.port;
    }
};

inline constexpr Endpoint kInvalidEndpoint{0, 0};

// Abstract packet transport. Implementations: a real non-blocking UDP socket,
// a per-peer queue fed by a socket demultiplexer, or the LinkEmulator.
class ITransport {
  public:
    virtual ~ITransport() = default;
    virtual bool send(const Endpoint& to, const void* data, size_t length) = 0;
    // Returns true and fills `received` when a packet was read. When no packet is
    // available it returns false and leaves `received` untouched.
    virtual bool recv(Endpoint& from, void* data, size_t capacity, size_t& received) = 0;
};

enum class RecvResult {
    Data,
    WouldBlock,
    Error,
};

class UdpSocket {
  public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;

    bool open();
    bool bind(const Endpoint& endpoint);
    void close();
    bool set_nonblocking(bool nonblocking);
    bool set_reuse_address(bool reuse);

    bool send_to(const Endpoint& to, const void* data, size_t length);
    RecvResult recv_from(Endpoint& from, void* data, size_t capacity, size_t& received);

    int fd() const { return fd_; }
    bool valid() const { return fd_ >= 0; }
    Endpoint local_endpoint() const;
    int last_error() const { return last_error_; }
    std::string last_error_string() const;

    static bool parse_ipv4(const std::string& text, uint32_t& address);
    static std::string format_endpoint(const Endpoint& endpoint);

  private:
    void set_error(int error);

    int fd_ = -1;
    int last_error_ = 0;
};

} // namespace netsync
