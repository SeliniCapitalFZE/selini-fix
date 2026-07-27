// Minimal raw-socket FIX 4.4 initiator session (header-only): TCP connection,
// sequence numbers, HMAC logon, and heartbeat/test-request handling. hffix does
// the FIX framing (BodyLength/CheckSum); this adds the transport + session layer.
#pragma once

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/fix_auth.hpp"
#include "common/log.hpp"
#include "hffix.hpp"
#include "hffix_fields.hpp"

namespace fix
{

/// A field value, or "-" when the message does not carry it.
inline std::string or_dash(const std::string& v) { return v.empty() ? "-" : v; }

/// Thrown when the gateway refuses or never completes the logon.
class LogonError : public std::runtime_error
{
 public:
    using std::runtime_error::runtime_error;
};

/// A parsed inbound FIX message: MsgType plus fields in wire order (repeating
/// groups preserved). `get` returns the first occurrence of a tag.
struct Message
{
    std::string msg_type;
    std::vector<std::pair<int, std::string>> fields;  // includes tag 35; excludes 8/9/10

    std::string get(int tag, const std::string& def = {}) const
    {
        for (const auto& [t, v] : fields)
            if (t == tag)
                return v;
        return def;
    }
};

struct SessionConfig
{
    std::string host;
    std::string port;
    std::string sender_comp_id;
    std::string target_comp_id;
    std::string api_key;      // tag 554
    std::string hmac_secret;  // signs tag 96
};

/// A New Order Single (35=D) to marshal. This sample sends basic market orders.
struct NewOrder
{
    std::string cl_ord_id;  // 11
    std::string symbol;     // 55
    std::string side;       // 54: "1"=Buy, "2"=Sell
    std::string qty;        // 38
};

/// HeartBtInt (tag 108), seconds. Fixed: this client just streams one symbol.
constexpr int kHeartBtInt = 30;

/// Total time connect() will spend (across all resolved addresses) trying to
/// establish the TCP connection before giving up.
constexpr int kConnectTimeoutMs = 5000;

class Session
{
 public:
    explicit Session(SessionConfig cfg) : cfg_(std::move(cfg)) {}
    ~Session() { close(); }

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /// Resolve host:port and open a TCP connection, spending at most
    /// kConnectTimeoutMs in total across all resolved addresses (a hung SYN no
    /// longer blocks for the OS default of ~minutes).
    void connect()
    {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        const int rc = ::getaddrinfo(cfg_.host.c_str(), cfg_.port.c_str(), &hints, &res);
        if (rc != 0)
            throw std::runtime_error("getaddrinfo(" + cfg_.host + ":" + cfg_.port + "): " + gai_strerror(rc));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kConnectTimeoutMs);
        int fd = -1;
        int last_errno = ETIMEDOUT;  // reported if every attempt runs out the clock
        for (addrinfo* ai = res; ai != nullptr; ai = ai->ai_next)
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0)
            {
                last_errno = ETIMEDOUT;
                break;
            }
            fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd < 0)
            {
                last_errno = errno;
                continue;
            }
            if (connect_with_timeout(fd, ai->ai_addr, ai->ai_addrlen, static_cast<int>(remaining)))
                break;  // connected
            last_errno = errno;
            ::close(fd);
            fd = -1;
        }
        ::freeaddrinfo(res);
        if (fd < 0)
            throw std::runtime_error("could not connect to " + cfg_.host + ":" + cfg_.port + " within " +
                                     std::to_string(kConnectTimeoutMs) + "ms (" + std::strerror(last_errno) + ")");
        sock_ = fd;
    }

    void close()
    {
        if (sock_ >= 0)
        {
            ::close(sock_);
            sock_ = -1;
        }
    }

    /// Send Logon (35=A) and wait for the inbound Logon ack; throw on reject/timeout.
    void logon()
    {
        if (cfg_.api_key.empty() || cfg_.hmac_secret.empty())
            throw LogonError("FIX_API_KEY / FIX_HMAC_SECRET are required to build the Logon");

        seq_ = 0;  // recovery disabled on MD sessions: reset sequence on every logon
        ++seq_;    // this Logon is seq 1
        const std::string st = utc_now();
        const std::string sig = fixauth::sign(cfg_.hmac_secret, st, std::to_string(seq_),
                                              cfg_.sender_comp_id, cfg_.target_comp_id);
        const Fields body{
            {hffix::tag::EncryptMethod, "0"},
            {hffix::tag::HeartBtInt, std::to_string(kHeartBtInt)},
            {hffix::tag::ResetSeqNumFlag, "Y"},
            {hffix::tag::Password, cfg_.api_key},
            {hffix::tag::RawData, sig},
        };
        send_raw(build_frame("A", seq_, st, body));

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        Message m;
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       deadline - std::chrono::steady_clock::now()).count();
            if (!read_message(m, static_cast<int>(remaining)))
                continue;
            if (m.msg_type == "A")
                return;  // success
            if (m.msg_type == "5")
                throw LogonError("logon rejected with Logout (35=5)");
            if (m.msg_type == "3")
                throw LogonError("logon rejected (35=3): SessionRejectReason(373)=" +
                                 or_dash(m.get(373)) + " RefTagID(371)=" + or_dash(m.get(371)));
            if (m.msg_type == "1")
                send_heartbeat(m.get(hffix::tag::TestReqID));
        }
        throw LogonError("no Logon response within 10s");
    }

    /// Send MarketDataRequest (35=V). depth -> tag 264 (0=full book, 1=top,
    /// N=best N tiers, max 7). sub_type: 1=subscribe, 2=unsubscribe.
    void send_md_request(const std::string& symbol, int depth, int sub_type = 1)
    {
        send_msg("V", md_request_body(symbol, depth, sub_type));
    }

    /// Marshal a New Order Single (35=D) to the wire WITHOUT sending: no socket,
    /// no seq change. MsgSeqNum is a display placeholder (1). For the marshal-only
    /// mode of oe.
    std::string build_order(const NewOrder& o) const
    {
        return build_frame("D", 1, utc_now(), new_order_single_body(o));
    }

    /// Send a New Order Single (35=D) on the live session. Only reached when
    /// oe is run with --send (see oe_main.cpp).
    void send_order(const NewOrder& o)
    {
        send_msg("D", new_order_single_body(o));
    }

    void logout()
    {
        if (sock_ < 0)
            return;
        try
        {
            send_msg("5", Fields{});
        }
        catch (const std::exception&)
        {
            return;
        }
        // Briefly wait for the gateway's Logout so its acceptor tears down cleanly.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        Message m;
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       deadline - std::chrono::steady_clock::now()).count();
            try
            {
                if (read_message(m, static_cast<int>(remaining)) && m.msg_type == "5")
                    break;
            }
            catch (const std::exception&)
            {
                break;
            }
        }
    }

    /// Receive loop: dispatch inbound messages until should_stop() or the peer
    /// disconnects. Every application message (W/X/Y/8/3/9/j...) is handed to
    /// `on_app_message`, which switches on `msg_type`. Session-level housekeeping
    /// (our Heartbeat, TestRequest replies, Logout) is handled here.
    void run(const std::function<void(const Message&)>& on_app_message,
             const std::function<bool()>& should_stop)
    {
        using clock = std::chrono::steady_clock;
        const auto hb = std::chrono::seconds(kHeartBtInt);
        auto last_send = clock::now();  // we've just sent our first app message

        Message m;
        while (!should_stop())
        {
            // Emit our own Heartbeat if quiet for a full interval, independent of
            // inbound flow (the server drops a silent client within 2x the interval
            // even while flooding us with quotes).
            if (clock::now() - last_send >= hb)
            {
                send_heartbeat();
                last_send = clock::now();
            }
            const auto until_hb = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      hb - (clock::now() - last_send)).count();
            if (!read_message(m, static_cast<int>(until_hb > 0 ? until_hb : 0)))
                continue;

            if (m.msg_type == "1")  // TestRequest
            {
                send_heartbeat(m.get(hffix::tag::TestReqID));
                last_send = clock::now();
            }
            else if (m.msg_type == "5")  // server-initiated Logout
                return;
            else if (m.msg_type == "0" || m.msg_type == "2")
                continue;  // Heartbeat / ResendRequest: nothing actionable here
            else
                on_app_message(m);  // W/X/Y (MD) or 8/3/9/j (OE)
        }
    }

 private:
    using Fields = std::vector<std::pair<int, std::string>>;

    /// Non-blocking connect on `fd` bounded by timeout_ms. Returns true on
    /// success (leaving fd back in blocking mode, as the rest of the session
    /// expects). On failure/timeout returns false with errno set (ETIMEDOUT if
    /// the SYN did not complete in time).
    static bool connect_with_timeout(int fd, const sockaddr* addr, socklen_t len, int timeout_ms)
    {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags < 0)
            return false;
        if (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
            return false;

        const int rc = ::connect(fd, addr, len);
        if (rc != 0 && errno != EINPROGRESS)
            return false;  // immediate failure (e.g. ECONNREFUSED)

        if (rc != 0)  // in progress: wait (bounded) for the socket to become writable
        {
            pollfd pfd{fd, POLLOUT, 0};
            int pr;
            do { pr = ::poll(&pfd, 1, timeout_ms); } while (pr < 0 && errno == EINTR);
            if (pr < 0)
                return false;  // poll failed (errno set)
            if (pr == 0)
            {
                errno = ETIMEDOUT;
                return false;  // timed out
            }
            // Writable: the real connect result is in SO_ERROR, not poll's revents.
            int so_error = 0;
            socklen_t so_len = sizeof(so_error);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_len) < 0)
                return false;
            if (so_error != 0)
            {
                errno = so_error;
                return false;
            }
        }

        if (::fcntl(fd, F_SETFL, flags) < 0)  // restore blocking mode
            return false;
        return true;
    }

    std::string utc_now() const
    {
        using namespace std::chrono;
        const auto now = system_clock::now();
        const auto secs = time_point_cast<seconds>(now);
        const auto ms = duration_cast<milliseconds>(now - secs).count();
        const std::time_t tt = system_clock::to_time_t(secs);
        std::tm tm{};
        gmtime_r(&tt, &tm);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d:%02d:%02d.%03d",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                      tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms));
        return buf;
    }

    std::string build_frame(std::string_view msg_type, uint64_t seq,
                            std::string_view sending_time, const Fields& body) const
    {
        // Our outbound messages (logon / MD request / heartbeat) are all small.
        std::array<char, 8192> buf{};
        hffix::message_writer w(buf.data(), buf.size());
        w.push_back_header("FIX.4.4");  // writes 8 and 9
        w.push_back_string(hffix::tag::MsgType, msg_type);
        w.push_back_string(hffix::tag::SenderCompID, cfg_.sender_comp_id);
        w.push_back_string(hffix::tag::TargetCompID, cfg_.target_comp_id);
        w.push_back_int(hffix::tag::MsgSeqNum, seq);
        w.push_back_string(hffix::tag::SendingTime, sending_time);
        for (const auto& [tag, value] : body)
            w.push_back_string(tag, value);
        w.push_back_trailer();  // writes 10 (CheckSum), backfills 9 (BodyLength)
        return std::string(w.message_begin(), w.message_size());
    }

    Fields md_request_body(const std::string& symbol, int depth, int sub_type) const
    {
        // Per spec v1.5 Market Data Request table.
        return {
            {hffix::tag::MDReqID, "0"},  // spec: 0 (ignored)
            {hffix::tag::SubscriptionRequestType, std::to_string(sub_type)},
            {hffix::tag::MarketDepth, std::to_string(depth)},  // 0=full book, 1=top, N=best N (max 7)
            {hffix::tag::MDUpdateType, "0"},  // full refresh (incrementals not honored)
            {hffix::tag::NoMDEntryTypes, "2"},
            {hffix::tag::MDEntryType, "0"},  // Bid
            {hffix::tag::MDEntryType, "1"},  // Offer
            {hffix::tag::NoRelatedSym, "1"},
            {hffix::tag::Symbol, symbol},
        };
    }

    Fields new_order_single_body(const NewOrder& o) const
    {
        // Per spec v1.5 New Order Single (35=D) table, in doc field order. This
        // sample sends market orders only (40=1): Price(44) and TimeInForce(59)
        // are omitted per spec ("For Market orders, please leave empty").
        return {
            {hffix::tag::ClOrdID, o.cl_ord_id},     // 11
            {hffix::tag::Symbol, o.symbol},         // 55
            {hffix::tag::Side, o.side},             // 54
            {hffix::tag::OrdType, "1"},             // 40 = Market
            {hffix::tag::OrderQty, o.qty},          // 38
            {hffix::tag::TransactTime, utc_now()},  // 60
        };
    }

    void send_raw(const std::string& frame)
    {
        if (sock_ < 0)
            throw std::runtime_error("send on closed socket");
        size_t sent = 0;
        while (sent < frame.size())
        {
            const ssize_t n = ::send(sock_, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                throw std::runtime_error(std::string("send failed: ") + std::strerror(errno));
            }
            sent += static_cast<size_t>(n);
        }
        logs::send(frame);
    }

    void send_msg(std::string_view msg_type, const Fields& body)
    {
        ++seq_;
        send_raw(build_frame(msg_type, seq_, utc_now(), body));
    }

    void send_heartbeat(const std::string& test_req_id = {})
    {
        Fields body;
        if (!test_req_id.empty())
            body.emplace_back(hffix::tag::TestReqID, test_req_id);
        send_msg("0", body);
    }

    /// Pull one complete message out of buffer_ (erasing it). False if none ready.
    bool next_message(Message& out)
    {
        if (buffer_.empty())
            return false;
        hffix::message_reader r(buffer_.data(), buffer_.data() + buffer_.size());
        if (!r.is_complete())
            return false;
        if (!r.is_valid())
            throw std::runtime_error("received an invalid/unintelligible FIX message");

        out.fields.clear();
        out.msg_type = r.message_type()->value().as_string();
        for (auto it = r.begin(); it != r.end(); ++it)
            out.fields.emplace_back(it->tag(), it->value().as_string());

        const hffix::message_reader next = r.next_message_reader();
        const size_t consumed = static_cast<size_t>(next.buffer_begin() - buffer_.data());
        logs::recv(std::string_view(buffer_.data(), consumed));
        buffer_.erase(0, consumed);
        return true;
    }

    /// Return a buffered message, else poll+recv once within timeout_ms.
    bool read_message(Message& out, int timeout_ms)
    {
        if (next_message(out))
            return true;

        pollfd pfd{sock_, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, timeout_ms);
        if (pr < 0)
        {
            if (errno == EINTR)
                return false;  // interrupted (e.g. SIGINT); caller re-checks should_stop
            throw std::runtime_error(std::string("poll failed: ") + std::strerror(errno));
        }
        if (pr == 0)
            return false;  // timeout

        char chunk[8192];
        const ssize_t n = ::recv(sock_, chunk, sizeof(chunk), 0);
        if (n < 0)
        {
            if (errno == EINTR)
                return false;
            throw std::runtime_error(std::string("recv failed: ") + std::strerror(errno));
        }
        if (n == 0)
            throw std::runtime_error("peer closed the connection");
        buffer_.append(chunk, static_cast<size_t>(n));
        return next_message(out);
    }

    SessionConfig cfg_;
    int sock_ = -1;
    uint64_t seq_ = 0;
    std::string buffer_;  // inbound byte accumulator
};

}  // namespace fix
