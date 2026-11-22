#include "netsync/socket.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace netsync {
namespace {

sockaddr_in to_sockaddr(const Endpoint& endpoint) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(endpoint.port);
    addr.sin_addr.s_addr = htonl(endpoint.address);
    return addr;
}

Endpoint from_sockaddr(const sockaddr_in& addr) {
    Endpoint endpoint;
    endpoint.address = ntohl(addr.sin_addr.s_addr);
    endpoint.port = ntohs(addr.sin_port);
    return endpoint;
}

bool would_block(int error) { return error == EAGAIN || error == EWOULDBLOCK; }

} // namespace

UdpSocket::~UdpSocket() { close(); }

UdpSocket::UdpSocket(UdpSocket&& other) noexcept : fd_(other.fd_), last_error_(other.last_error_) {
    other.fd_ = -1;
    other.last_error_ = 0;
}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        last_error_ = other.last_error_;
        other.fd_ = -1;
        other.last_error_ = 0;
    }
    return *this;
}

void UdpSocket::set_error(int error) { last_error_ = error; }

bool UdpSocket::open() {
    if (fd_ >= 0) {
        return true;
    }
    fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd_ < 0) {
        set_error(errno);
        return false;
    }
    return true;
}

bool UdpSocket::bind(const Endpoint& endpoint) {
    if (!valid() && !open()) {
        return false;
    }
    const sockaddr_in addr = to_sockaddr(endpoint);
    if (::bind(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        set_error(errno);
        return false;
    }
    return true;
}

void UdpSocket::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool UdpSocket::set_nonblocking(bool nonblocking) {
    if (!valid()) {
        set_error(EBADF);
        return false;
    }
    const int flags = ::fcntl(fd_, F_GETFL, 0);
    if (flags < 0) {
        set_error(errno);
        return false;
    }
    int updated = flags;
    if (nonblocking) {
        updated |= O_NONBLOCK;
    } else {
        updated &= ~O_NONBLOCK;
    }
    if (::fcntl(fd_, F_SETFL, updated) != 0) {
        set_error(errno);
        return false;
    }
    return true;
}

bool UdpSocket::set_reuse_address(bool reuse) {
    if (!valid()) {
        set_error(EBADF);
        return false;
    }
    const int value = reuse ? 1 : 0;
    if (::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &value, sizeof(value)) != 0) {
        set_error(errno);
        return false;
    }
    return true;
}

bool UdpSocket::send_to(const Endpoint& to, const void* data, size_t length) {
    if (!valid()) {
        set_error(EBADF);
        return false;
    }
    const sockaddr_in addr = to_sockaddr(to);
    for (;;) {
        const ssize_t sent =
            ::sendto(fd_, data, length, 0, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            set_error(errno);
            return false;
        }
        return static_cast<size_t>(sent) == length;
    }
}

RecvResult UdpSocket::recv_from(Endpoint& from, void* data, size_t capacity, size_t& received) {
    if (!valid()) {
        set_error(EBADF);
        return RecvResult::Error;
    }
    for (;;) {
        sockaddr_in addr{};
        socklen_t addr_length = sizeof(addr);
        const ssize_t count =
            ::recvfrom(fd_, data, capacity, 0, reinterpret_cast<sockaddr*>(&addr), &addr_length);
        if (count < 0) {
            const int error = errno;
            if (error == EINTR) {
                continue;
            }
            set_error(error);
            return would_block(error) ? RecvResult::WouldBlock : RecvResult::Error;
        }
        from = from_sockaddr(addr);
        received = static_cast<size_t>(count);
        return RecvResult::Data;
    }
}

Endpoint UdpSocket::local_endpoint() const {
    if (!valid()) {
        return kInvalidEndpoint;
    }
    sockaddr_in addr{};
    socklen_t length = sizeof(addr);
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
        return kInvalidEndpoint;
    }
    return from_sockaddr(addr);
}

std::string UdpSocket::last_error_string() const {
    if (last_error_ == 0) {
        return "no error";
    }
    char buffer[256] = {};
    const char* text = std::strerror(last_error_);
    std::snprintf(buffer, sizeof(buffer), "%s (errno %d)", text, last_error_);
    return std::string(buffer);
}

bool UdpSocket::parse_ipv4(const std::string& text, uint32_t& address) {
    in_addr parsed{};
    if (::inet_pton(AF_INET, text.c_str(), &parsed) != 1) {
        return false;
    }
    address = ntohl(parsed.s_addr);
    return true;
}

std::string UdpSocket::format_endpoint(const Endpoint& endpoint) {
    in_addr addr{};
    addr.s_addr = htonl(endpoint.address);
    char buffer[64] = {};
    if (::inet_ntop(AF_INET, &addr, buffer, sizeof(buffer)) == nullptr) {
        return "0.0.0.0:" + std::to_string(endpoint.port);
    }
    return std::string(buffer) + ":" + std::to_string(endpoint.port);
}

} // namespace netsync
