#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace voxel::net {

// An IPv4 address and port (both in host byte order).
struct Address {
    uint32_t ip = 0;
    uint16_t port = 0;

    // "host:port", "host" (then defaultPort) or ":port" (localhost). Host names are resolved.
    static std::optional<Address> parse(const std::string& text, uint16_t defaultPort = 0);
    static Address loopback(uint16_t port) { return {0x7F000001u, port}; }
    std::string toString() const;
    bool operator==(const Address& o) const { return ip == o.ip && port == o.port; }
    bool operator!=(const Address& o) const { return !(*this == o); }
};

// A non-blocking UDP socket (Linux/macOS sockets or Winsock).
class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // Binds to all interfaces on `port` (0 = any free port). False on failure (port in use...).
    bool open(uint16_t port);
    void close();
    bool isOpen() const { return m_handle != kInvalid; }
    uint16_t localPort() const { return m_port; }

    bool send(const Address& to, const void* data, size_t size);
    // One datagram into buffer: its size, or -1 when there is nothing to read.
    int receive(Address& from, void* buffer, size_t capacity);

private:
    static constexpr intptr_t kInvalid = -1;
    intptr_t m_handle = kInvalid;
    uint16_t m_port = 0;
};

} // namespace voxel::net
