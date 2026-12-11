#include "voxel/net/Socket.h"
#include "voxel/core/Log.h"
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using socklen_t = int;
using NativeSocket = SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
using NativeSocket = int;
#endif

namespace voxel::net {

namespace {
#ifdef _WIN32
struct WinsockInit {
    bool ok = false;
    WinsockInit() {
        WSADATA d;
        ok = WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }
    ~WinsockInit() {
        if (ok) WSACleanup();
    }
};
bool ensureSockets() {
    static WinsockInit init;
    return init.ok;
}
#else
bool ensureSockets() { return true; }
#endif

sockaddr_in toSockaddr(const Address& a) {
    sockaddr_in s{};
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = htonl(a.ip);
    s.sin_port = htons(a.port);
    return s;
}
} // namespace

std::optional<Address> Address::parse(const std::string& text, uint16_t defaultPort) {
    std::string host = text;
    uint16_t port = defaultPort;
    if (const size_t colon = text.rfind(':'); colon != std::string::npos) {
        host = text.substr(0, colon);
        const int p = std::atoi(text.c_str() + colon + 1);
        if (p <= 0 || p > 65535) return std::nullopt;
        port = uint16_t(p);
    }
    if (host.empty()) host = "127.0.0.1";
    if (!ensureSockets()) return std::nullopt;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return std::nullopt;
    Address a;
    a.ip = ntohl(reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr);
    a.port = port;
    freeaddrinfo(res);
    return a;
}

std::string Address::toString() const {
    return std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 255) + "." + std::to_string((ip >> 8) & 255) +
           "." + std::to_string(ip & 255) + ":" + std::to_string(port);
}

UdpSocket::~UdpSocket() { close(); }

bool UdpSocket::open(uint16_t port) {
    close();
    if (!ensureSockets()) return false;
    const auto h = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#ifdef _WIN32
    if (h == INVALID_SOCKET) return false;
#else
    if (h < 0) return false;
#endif
    m_handle = intptr_t(h);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (::bind(h, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        log::warn("net: cannot bind UDP port ", port);
        close();
        return false;
    }
#ifdef _WIN32
    u_long nonBlocking = 1;
    ioctlsocket(h, FIONBIO, &nonBlocking);
#else
    fcntl(int(h), F_SETFL, fcntl(int(h), F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    getsockname(h, reinterpret_cast<sockaddr*>(&bound), &len);
    m_port = ntohs(bound.sin_port);
    return true;
}

void UdpSocket::close() {
    if (m_handle == kInvalid) return;
#ifdef _WIN32
    closesocket(SOCKET(m_handle));
#else
    ::close(int(m_handle));
#endif
    m_handle = kInvalid;
    m_port = 0;
}

bool UdpSocket::send(const Address& to, const void* data, size_t size) {
    if (m_handle == kInvalid) return false;
    const sockaddr_in s = toSockaddr(to);
    const auto sent = ::sendto(NativeSocket(m_handle), static_cast<const char*>(data), int(size), 0,
                               reinterpret_cast<const sockaddr*>(&s), sizeof(s));
    return sent >= 0 && size_t(sent) == size;
}

int UdpSocket::receive(Address& from, void* buffer, size_t capacity) {
    if (m_handle == kInvalid) return -1;
    sockaddr_in s{};
    socklen_t len = sizeof(s);
    const auto n = ::recvfrom(NativeSocket(m_handle), static_cast<char*>(buffer), int(capacity), 0,
                              reinterpret_cast<sockaddr*>(&s), &len);
    if (n < 0) return -1; // would block (or an ICMP error from a closed port on Windows): nothing to read
    from.ip = ntohl(s.sin_addr.s_addr);
    from.port = ntohs(s.sin_port);
    return int(n);
}

} // namespace voxel::net
