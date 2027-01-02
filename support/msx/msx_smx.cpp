// SPDX-License-Identifier: GPL-3.0-or-later

#include "msx_smx.h"
#include "../../shmem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <unistd.h>

namespace {

using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

constexpr unsigned MaxConnections = 4;
constexpr size_t MaxData = 2048;
constexpr size_t MaxCommand = 2148;
constexpr size_t QueueLimit = 16384;

// UNAPI error codes used in the ESP command replies.
enum Error : uint8_t {
    Ok, NotImplemented, NoNetwork, NoData, InvalidParameter,
    InvalidIp = 6, DnsError = 8, NoFreeConnection, ConnectionExists,
    NoConnection, ConnectionState, BufferError
};

enum TcpState : uint8_t { Closed = 0, Listening = 1, Connecting = 2,
                          Established = 4, CloseWait = 7 };

uint16_t le16(const Bytes& data, size_t offset)
{
    return data[offset] | (uint16_t(data[offset + 1]) << 8);
}

void append16(Bytes& data, uint16_t value)
{
    data.push_back(value & 0xFF);
    data.push_back(value >> 8);
}

void append_ip(Bytes& data, const in_addr& address)
{
    const auto* bytes = reinterpret_cast<const uint8_t*>(&address.s_addr);
    data.insert(data.end(), bytes, bytes + 4);
}

sockaddr_in make_address(const Bytes& data, size_t offset)
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    memcpy(&address.sin_addr.s_addr, &data[offset], 4);
    address.sin_port = htons(le16(data, offset + 4));
    return address;
}

uint16_t local_port(int fd)
{
    sockaddr_in address{};
    socklen_t size = sizeof(address);
    return getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) == 0
        ? ntohs(address.sin_port) : 0;
}

in_addr local_address()
{
    // Ask the kernel which local address it would route Internet traffic
    // through. UDP connect selects a route without sending a datagram.
    sockaddr_in route{};
    route.sin_family = AF_INET;
    route.sin_addr.s_addr = htonl(0x01010101);
    route.sin_port = htons(53);
    const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        sockaddr_in local{};
        socklen_t size = sizeof(local);
        const bool ok = connect(fd, reinterpret_cast<sockaddr*>(&route), sizeof(route)) == 0 &&
                        getsockname(fd, reinterpret_cast<sockaddr*>(&local), &size) == 0;
        close(fd);
        if (ok) return local.sin_addr;
    }

    in_addr address{};
    ifaddrs* list;
    if (getifaddrs(&list) == 0) {
        for (auto* it = list; it; it = it->ifa_next) {
            if (it->ifa_addr && it->ifa_addr->sa_family == AF_INET &&
                (it->ifa_flags & IFF_UP) && !(it->ifa_flags & IFF_LOOPBACK)) {
                address = reinterpret_cast<sockaddr_in*>(it->ifa_addr)->sin_addr;
                break;
            }
        }
        freeifaddrs(list);
    }
    return address;
}

in_addr dns_address()
{
    in_addr address{};
    FILE* file = fopen("/etc/resolv.conf", "r");
    if (file) {
        char line[256], server[64];
        while (fgets(line, sizeof(line), file)) {
            if (sscanf(line, " nameserver %63s", server) == 1 &&
                inet_pton(AF_INET, server, &address) == 1) break;
        }
        fclose(file);
    }
    return address;
}

struct Connection {
    int fd = -1;
    int listener = -1;
    uint16_t port = 0;
    bool resident = false;
    TcpState state = Closed;
    sockaddr_in peer{};
    Clock::time_point deadline{};
    Bytes incoming, outgoing;

    void clear()
    {
        if (fd >= 0) close(fd);
        if (listener >= 0) close(listener);
        *this = Connection{};
    }

    void pump(Clock::time_point now)
    {
        if (state == Listening) {
            socklen_t size = sizeof(peer);
            const int accepted = accept4(fd, reinterpret_cast<sockaddr*>(&peer), &size,
                                         SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (accepted < 0) return;
            listener = fd;
            fd = accepted;
            state = Established;
        }
        if (state == Connecting) {
            pollfd entry{fd, POLLOUT, 0};
            if (poll(&entry, 1, 0) > 0) {
                int error;
                socklen_t size = sizeof(error);
                state = getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error
                    ? Closed : Established;
            } else if (now >= deadline) {
                state = Closed;
            }
        }
        if ((state == Established || state == CloseWait) && !outgoing.empty()) {
            const ssize_t sent = send(fd, outgoing.data(), outgoing.size(), MSG_NOSIGNAL);
            if (sent > 0) outgoing.erase(outgoing.begin(), outgoing.begin() + sent);
            else if (sent < 0 && errno != EAGAIN && errno != EINTR) state = Closed;
        }
        if (state == Established && incoming.size() < QueueLimit) {
            const size_t old_size = incoming.size();
            incoming.resize(std::min(QueueLimit, old_size + MaxData));
            const ssize_t count = recv(fd, incoming.data() + old_size, incoming.size() - old_size, 0);
            incoming.resize(old_size + std::max<ssize_t>(0, count));
            if (count == 0) state = CloseWait;
            else if (count < 0 && errno != EAGAIN && errno != EINTR) state = Closed;
        }
    }
};

using Connections = std::array<Connection, MaxConnections>;

Connection* get_connection(Connections& table, uint8_t handle)
{
    if (!handle || handle > table.size()) return nullptr;
    auto& connection = table[handle - 1];
    return connection.fd >= 0 ? &connection : nullptr;
}

uint8_t free_handle(Connections& table)
{
    for (unsigned i = 0; i < table.size(); ++i)
        if (table[i].fd < 0) return i + 1;
    return 0;
}

unsigned free_count(const Connections& table)
{
    return std::count_if(table.begin(), table.end(),
                         [](const Connection& connection) { return connection.fd < 0; });
}

Error close_connection(Connections& table, const Bytes& data)
{
    if (data.size() != 1) return InvalidParameter;
    if (data[0] == 0) {
        for (auto& connection : table)
            if (!connection.resident) connection.clear();
        return Ok;
    }
    auto* connection = get_connection(table, data[0]);
    if (!connection) return NoConnection;
    connection->clear();
    return Ok;
}

Error socket_error()
{
    return errno == EADDRINUSE ? ConnectionExists : NoNetwork;
}

Error open_tcp(Connections& table, const Bytes& data, Bytes& reply)
{
    if (data.size() < 11 || (data[10] & 0xF0)) return InvalidParameter;
    const auto peer = make_address(data, 0);
    const uint16_t port = le16(data, 6);
    const uint16_t timeout = le16(data, 8);
    const bool passive = data[10] & 1;
    if ((data[10] & 4) || (passive && peer.sin_addr.s_addr)) return NotImplemented;
    if (!port || (!passive && (!peer.sin_addr.s_addr || !peer.sin_port)) ||
        (timeout > 1080 && timeout != 0xFFFF)) return InvalidParameter;

    const uint8_t handle = free_handle(table);
    if (!handle) return NoFreeConnection;
    auto& connection = table[handle - 1];
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return NoNetwork;
    connection.fd = fd;
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(port == 0xFFFF ? 0 : port);
    if ((passive || port != 0xFFFF) &&
        bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
        const auto error = socket_error();
        connection.clear();
        return error;
    }
    if (passive) {
        if (listen(fd, 1) < 0) {
            const auto error = socket_error();
            connection.clear();
            return error;
        }
        connection.state = Listening;
    } else {
        const int result = connect(fd, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer));
        if (result < 0 && errno != EINPROGRESS && errno != EWOULDBLOCK) {
            const auto error = socket_error();
            connection.clear();
            return error;
        }
        connection.state = result < 0 ? Connecting : Established;
    }
    connection.port = local_port(fd);
    connection.resident = data[10] & 2;
    connection.peer = peer;
    connection.deadline = timeout == 0xFFFF ? Clock::time_point::max()
        : Clock::now() + std::chrono::seconds(timeout ? timeout : 30);
    reply = {handle};
    return Ok;
}

Error open_udp(Connections& table, const Bytes& data, Bytes& reply)
{
    if (data.size() != 3 || data[2] > 1) return InvalidParameter;
    const uint16_t port = le16(data, 0);
    if (!port || (port >= 0xFFF0 && port < 0xFFFF)) return InvalidParameter;
    const uint8_t handle = free_handle(table);
    if (!handle) return NoFreeConnection;

    const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return NoNetwork;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(port == 0xFFFF ? 0 : port);
    if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
        const auto error = socket_error();
        close(fd);
        return error;
    }
    auto& connection = table[handle - 1];
    connection.fd = fd;
    connection.port = local_port(fd);
    connection.resident = data[2];
    reply = {handle};
    return Ok;
}

Error tcp_command(Connections& table, uint8_t cmd, const Bytes& data, Bytes& reply)
{
    if (cmd == 17 ? data.size() < 3 : data.size() != (cmd == 16 ? 1 : 3))
        return InvalidParameter;
    auto* con = get_connection(table, data[0]);
    if (!con) return NoConnection;
    if (con->state == Closed && con->incoming.empty()) {
        con->clear();
        return NoConnection;
    }
    if (cmd == 16) {
        reply = {0, con->state};
        append16(reply, std::min(MaxData, con->incoming.size()));
        append16(reply, 0);
        append16(reply, std::min(MaxData, QueueLimit - con->outgoing.size()));
        append_ip(reply, con->peer.sin_addr);
        append16(reply, ntohs(con->peer.sin_port));
        append16(reply, con->port);
    } else if (cmd == 17) {
        if (data[1] & 0xFC) return InvalidParameter;
        if (con->state != Established && con->state != CloseWait) return ConnectionState;
        if (data.size() - 2 + con->outgoing.size() > QueueLimit) return BufferError;
        con->outgoing.insert(con->outgoing.end(), data.begin() + 2, data.end());
    } else {
        const size_t count = std::min({size_t(le16(data, 1)), MaxData, con->incoming.size()});
        if (count) {
            reply = {0, 0};
            reply.insert(reply.end(), con->incoming.begin(), con->incoming.begin() + count);
            con->incoming.erase(con->incoming.begin(), con->incoming.begin() + count);
        }
    }
    return Ok;
}

Error udp_command(Connections& table, uint8_t cmd, const Bytes& data, Bytes& reply)
{
    if (cmd == 11 ? data.size() < 7 : data.size() != (cmd == 12 ? 3 : 1))
        return InvalidParameter;
    auto* con = get_connection(table, data[0]);
    if (!con) return NoConnection;
    if (cmd == 11) {
        const auto dest = make_address(data, 1);
        return sendto(con->fd, data.data() + 7, data.size() - 7, 0,
                      reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)) < 0
            ? NoNetwork : Ok;
    }

    uint8_t buffer[MaxData];
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    const size_t limit = cmd == 12 ? std::min(MaxData, size_t(le16(data, 1))) : MaxData;
    const ssize_t count = recvfrom(con->fd, buffer, limit, cmd == 12 ? 0 : MSG_PEEK,
                                   reinterpret_cast<sockaddr*>(&from), &size);
    if (count < 0 && errno != EAGAIN) return NoNetwork;
    if (cmd == 10) {
        append16(reply, con->port);
        reply.push_back(count >= 0);
        append16(reply, std::max<ssize_t>(count, 0));
    } else if (cmd == 210) {
        reply.push_back(count >= 0);
        append16(reply, std::max<ssize_t>(count, 0));
        append_ip(reply, from.sin_addr);
        append16(reply, ntohs(from.sin_port));
    } else {
        if (count < 0) return NoData;
        append_ip(reply, from.sin_addr);
        append16(reply, ntohs(from.sin_port));
        reply.insert(reply.end(), buffer, buffer + count);
    }
    return Ok;
}

struct LookupResult {
    Error error = DnsError;
    in_addr address{};
};

LookupResult lookup(const std::string& name)
{
    LookupResult result;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &list) == 0) {
        result.error = Ok;
        result.address = reinterpret_cast<sockaddr_in*>(list->ai_addr)->sin_addr;
        freeaddrinfo(list);
    }
    return result;
}

class EspEndpoint {
public:
    void reset();
    void pump(Clock::time_point now);
    void feed(uint8_t byte, Clock::time_point now);

    std::deque<uint8_t> output;
    bool can_read() const { return output.size() < QueueLimit && !lookup_command; }

private:
    void close_connections();
    void quick(uint8_t cmd);
    void queue(Bytes response);
    void reply(uint8_t cmd, Error error, Bytes payload);
    Error command(uint8_t cmd, const Bytes& data, Bytes& payload);
    Error resolve(uint8_t cmd, const Bytes& data, Bytes& payload);

    Connections tcp, udp;
    Bytes pending, last_response;
    size_t expected = 0;
    Clock::time_point last_byte{};
    std::future<LookupResult> dns_job;
    uint8_t lookup_command = 0;
};

void EspEndpoint::close_connections()
{
    for (auto& connection : tcp) connection.clear();
    for (auto& connection : udp) connection.clear();
}

void EspEndpoint::reset()
{
    close_connections();
    output.clear();
    pending.clear();
    last_response.clear();
    lookup_command = 0;
}

void EspEndpoint::pump(Clock::time_point now)
{
    if (dns_job.valid() && dns_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto result = dns_job.get();
        if (lookup_command) {
            Bytes data;
            if (result.error == Ok) append_ip(data, result.address);
            reply(lookup_command, result.error, std::move(data));
            lookup_command = 0;
        }
    }

    for (auto& connection : tcp)
        if (connection.fd >= 0) connection.pump(now);
}

void EspEndpoint::queue(Bytes response)
{
    output.insert(output.end(), response.begin(), response.end());
    last_response = std::move(response);
}

void EspEndpoint::reply(uint8_t cmd, Error error, Bytes payload)
{
    Bytes response{cmd, error, uint8_t(payload.size() >> 8), uint8_t(payload.size())};
    response.insert(response.end(), payload.begin(), payload.end());
    queue(std::move(response));
}

void EspEndpoint::quick(uint8_t cmd)
{
    switch (cmd) {
        case 'R':
        case 'W': {
            close_connections();
            const std::string text = cmd == 'R' ? "R0SM-X TCP/IP UNAPI\r\nReady\r\n" : "Ready\r\n";
            queue(Bytes(text.begin(), text.end()));
            break;
        }
        case '?': queue({'O', 'K'}); break;
        case 'V': queue({'V', 1, 0}); break;
        case 'r': queue(last_response.empty() ? Bytes{'r', InvalidParameter} : last_response); break;
        case 'g': reply(cmd, Ok, {5, 'M', 'i', 'S', 'T', 'e', 'r', 0}); break;
        case 'b': reply(cmd, Ok, {'U', 'N', '3', '2', 'M', 'I', 'S', 'T', 0}); break;
        case 'Q': reply(cmd, Ok, {'O', 'F', 'F', ':', '3', '0'}); break;
        case 'c': reply(cmd, Ok, {0, 0, 0}); break;
        case 'S': case 'N': case 'D': case 'O': case 'o': case 'H': case 'h': case 'a':
            queue({cmd, Ok}); break;
        case 'G': queue({cmd, NoNetwork}); break;
        default: queue({cmd, NotImplemented}); break;
    }
}

Error EspEndpoint::resolve(uint8_t cmd, const Bytes& data, Bytes& payload)
{
    const bool extended = cmd == 206;
    if (data.empty() || (extended && (data.size() < 2 || (data[0] & 0xF8))))
        return InvalidParameter;
    std::string name(data.begin() + extended, data.end());
    if (!name.empty() && name.back() == 0) name.pop_back();
    if (name.empty() || name.size() > 253 ||
        std::any_of(name.begin(), name.end(), [](unsigned char ch) { return !ch || ch > 127; }))
        return InvalidParameter;

    in_addr numeric{};
    if (inet_pton(AF_INET, name.c_str(), &numeric) == 1) {
        append_ip(payload, numeric);
        return Ok;
    }
    if (extended && (data[0] & 2)) return InvalidIp;

    // getaddrinfo may wait for DNS retries. Keep it off Main's polling loop
    // and keep at most one lookup alive across core reloads.
    if (dns_job.valid()) return DnsError;
    try {
        std::packaged_task<LookupResult()> task([name]() { return lookup(name); });
        auto future = task.get_future();
        std::thread(std::move(task)).detach();
        dns_job = std::move(future);
        lookup_command = cmd;
    } catch (const std::system_error&) {
        return DnsError;
    }
    return Ok;
}

Error EspEndpoint::command(uint8_t cmd, const Bytes& data, Bytes& payload)
{
    switch (cmd) {
        case 1:
            if (data.size() != 1) return InvalidParameter;
            switch (data[0]) {
                case 1: payload = {0x2C, 0x44, 0x96, 0x1C, 4}; break;
                case 2: payload = {4, 4, uint8_t(free_count(tcp)), uint8_t(free_count(udp)), 0, 0}; break;
                case 3: append16(payload, 1500); append16(payload, MaxData); break;
                case 4: payload = {0xF7, 0, 0, 0, 0}; break;
                default: return InvalidParameter;
            }
            return Ok;
        case 2:
            if (data.size() != 1 || data[0] < 1 || data[0] > 6) return InvalidParameter;
            append_ip(payload, data[0] == 1 ? local_address() : data[0] == 5 ? dns_address() : in_addr{});
            return Ok;
        case 3:
            if (!data.empty()) return InvalidParameter;
            payload = {uint8_t(local_address().s_addr ? 2 : 0)};
            return Ok;
        case 6: case 206: return resolve(cmd, data, payload);
        case 8: return open_udp(udp, data, payload);
        case 9: return close_connection(udp, data);
        case 10: case 11: case 12: case 210: return udp_command(udp, cmd, data, payload);
        case 13: return open_tcp(tcp, data, payload);
        case 14: case 15: return close_connection(tcp, data);
        case 16: case 17: case 18: return tcp_command(tcp, cmd, data, payload);
        case 25:
            if (data.size() != 2 || data[0] != 0) return NotImplemented;
            payload = {3};
            return Ok;
        default: return NotImplemented;
    }
}

void EspEndpoint::feed(uint8_t byte, Clock::time_point now)
{
    if (now - last_byte > std::chrono::milliseconds(250)) pending.clear();
    last_byte = now;
    if (pending.empty()) {
        if (byte && strchr("RW?VSsgNDOoQcaGHhbwEIr", byte)) {
            quick(byte);
            return;
        }
        const bool framed = byte == 1 || byte == 2 || byte == 3 || byte == 6 ||
            (byte >= 8 && byte <= 18) || byte == 25 || byte == 26 || byte == 206 || byte == 210 ||
            (byte >= 129 && byte <= 143) || (byte >= 200 && byte <= 202) ||
            (byte && strchr("ABdUuZYzTC", byte));
        if (!framed) return;
    }
    pending.push_back(byte);

    if (pending.size() < 3) return;
    if (pending.size() == 3) {
        expected = 3 + (size_t(pending[1]) << 8) + pending[2];
        if (expected > MaxCommand + 3) pending.clear();
    }
    if (pending.size() != expected) return;
    const uint8_t cmd = pending[0];
    const Bytes data(pending.begin() + 3, pending.end());
    pending.clear();
    Bytes payload;
    const auto error = command(cmd, data, payload);
    if (!lookup_command) reply(cmd, error, std::move(payload));
}

// See smxwifi_mailbox.sv in the MSX core. One writer owns each pointer word.
// The low half counts FPGA TX bytes and the high half counts FPGA RX bytes.
constexpr uint32_t Base = 0x1FF00000;
constexpr uint32_t MapSize = 0x9000;
constexpr unsigned State = 0x00 / 4, CorePtrs = 0x08 / 4;
constexpr unsigned HostAck = 0x10 / 4, HostPtrs = 0x18 / 4;
constexpr unsigned TxRing = 0x1000 / 4, RxRing = 0x5000 / 4;
constexpr unsigned RingSize = 2048;

volatile uint32_t* mailbox;
uint32_t session;
uint16_t tx_read, rx_write;
Clock::time_point next_poll;
EspEndpoint esp;

void memory_barrier()
{
#if defined(__arm__)
    asm volatile("dmb sy" ::: "memory");
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
}

void publish_pointers()
{
    memory_barrier();
    mailbox[HostPtrs] = uint32_t(rx_write) << 16 | tx_read;
}

} // namespace

void msx_smx_start()
{
    msx_smx_stop();
    mailbox = static_cast<volatile uint32_t*>(shmem_map(Base, MapSize));
    if (!mailbox) return;
    mailbox[HostAck] = 0;
    next_poll = Clock::now() + std::chrono::milliseconds(5);
}

void msx_smx_stop()
{
    if (!mailbox) return;
    mailbox[HostAck] = 0;
    memory_barrier();
    shmem_unmap(const_cast<uint32_t*>(mailbox), MapSize);
    mailbox = nullptr;
    session = 0;
    esp.reset();
}

void msx_smx_poll()
{
    if (!mailbox) return;
    const auto now = Clock::now();
    if (now < next_poll) return;
    next_poll = now + std::chrono::milliseconds(1);

    const uint32_t state = mailbox[State];
    if (state != session) {
        esp.reset();
        session = state;
        tx_read = rx_write = 0;
        if ((state >> 16) != 0x534D) {
            mailbox[HostAck] = 0;
        } else {
            publish_pointers();
            memory_barrier();
            mailbox[HostAck] = state;
        }
    }
    if ((session >> 16) != 0x534D) return;

    memory_barrier();
    const uint32_t pointers = mailbox[CorePtrs];
    memory_barrier();
    const uint16_t tx_count = uint16_t(uint16_t(pointers) - tx_read);
    const uint16_t rx_count = uint16_t(rx_write - uint16_t(pointers >> 16));
    if (tx_count > RingSize || rx_count > RingSize) return;

    esp.pump(now);
    unsigned consumed = 0, produced = 0;
    while (consumed < tx_count && esp.can_read()) {
        esp.feed(mailbox[TxRing + 2 * (tx_read & (RingSize - 1))], now);
        ++tx_read;
        ++consumed;
    }
    while (produced < RingSize - rx_count && !esp.output.empty()) {
        mailbox[RxRing + 2 * (rx_write & (RingSize - 1))] = esp.output.front();
        esp.output.pop_front();
        ++rx_write;
        ++produced;
    }
    if ((consumed || produced) && mailbox[State] == session) publish_pointers();
}
