// oe - build a FIX New Order Single (35=D) from command-line flags and
// print the marshalled wire message. Without --send that is all it does; with
// --send it also runs the live path (connect/logon/send/execution-report
// handling) and TRANSMITS the order. Order fields come from flags; the
// connection identity (sender/target) from --config.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "common/fix_session.hpp"
#include "common/log.hpp"

namespace
{
// --- Execution Report (35=8) decoding, used by the live send path below. ---

const char* ord_status(const std::string& v)  // tag 39
{
    if (v == "0") return "New";
    if (v == "1") return "PartiallyFilled";
    if (v == "2") return "Filled";
    if (v == "4") return "Canceled";
    if (v == "8") return "Rejected";
    return "?";
}

/// True when OrdStatus(39) is terminal (Filled / Canceled / Rejected).
bool is_terminal(const fix::Message& m)
{
    const std::string s = m.get(39);
    return s == "2" || s == "4" || s == "8";
}

/// The reject reason, from OrdRejReason(103).
std::string reject_reason(const fix::Message& m)
{
    const std::string code = m.get(103);
    return code.empty() ? "OrdRejReason(103) not provided" : "OrdRejReason(103)=" + code;
}

void print_report(const fix::Message& m)
{
    const std::string status = m.get(39);
    if (status == "8")  // Rejected
    {
        logs::error("order REJECTED (ClOrdID=" + m.get(11) + "): " + reject_reason(m));
        return;
    }
    // Accepted / filled: ClOrdID, OrderID, symbol, and (on a fill) qty + price.
    std::string s = "order " + std::string(ord_status(status)) + " ClOrdID=" + m.get(11) +
                    " OrderID=" + m.get(37) + " " + m.get(55);
    if (status == "2")  // Filled
        s += " fillQty=" + m.get(14) + " px=" + m.get(6);
    logs::info(s);
}

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

void usage(const char* prog)
{
    std::cerr <<
        "Usage: " << prog << " --config PATH --symbol SYM --side buy|sell --qty QTY\n"
        "                 [--clordid ID] [--send]\n"
        "  Build a market New Order Single (35=D) and print the marshalled FIX message.\n"
        "  Without --send this is all it does; with --send it connects, logs on,\n"
        "  and TRANSMITS the order (a REAL order against the configured endpoint).\n\n"
        "  --config PATH    JSON config; uses root host/sender/secret + oe{port,target[,host]}\n"
        "  --symbol SYM     symbol, formatted BASE/QUOTE\n"
        "  --side           buy | sell\n"
        "  --qty QTY        order quantity\n"
        "  --clordid ID     ClOrdID (tag 11); auto-generated if omitted\n"
        "  --send           transmit the order live (otherwise marshal-only)\n"
        "  -h, --help       this help\n";
}

std::string req_string(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || j.at(key).is_null())
        throw std::runtime_error(std::string("config key \"") + key + "\" is required");
    const auto& v = j.at(key);
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_number())
        return v.dump();
    throw std::runtime_error(std::string("config key \"") + key + "\" must be a string");
}

/// Fetch a required nested object (e.g. "secret", "oe") from the config root.
const nlohmann::json& req_obj(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || !j.at(key).is_object())
        throw std::runtime_error(std::string("config object \"") + key + "\" is required");
    return j.at(key);
}

std::string gen_clordid()
{
    return "OE-" + std::to_string(static_cast<long long>(std::time(nullptr))) + "-" +
           std::to_string(static_cast<long long>(::getpid()));
}

// Live send path (reached with --send). Connect, log on, send the order, print
// Execution Reports until a terminal status or a 10s timeout, then log out.
int run_live_order(const fix::SessionConfig& cfg, const fix::NewOrder& order)
{
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    try
    {
        fix::Session s(cfg);
        logs::info("connecting to " + cfg.host + ":" + cfg.port + " as " + cfg.sender_comp_id +
                   " -> " + cfg.target_comp_id + " ...");
        s.connect();
        s.logon();
        logs::info("logged on; sending order " + order.cl_ord_id);
        s.send_order(order);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        s.run(
            [&](const fix::Message& m) {
                if (m.msg_type == "8")  // ExecutionReport
                {
                    print_report(m);
                    if (is_terminal(m))
                        g_stop.store(true);
                }
                else if (m.msg_type == "3")  // session-level Reject
                {
                    logs::error("order rejected (35=3): SessionRejectReason(373)=" + fix::or_dash(m.get(373)) +
                                " RefTagID(371)=" + fix::or_dash(m.get(371)) +
                                " RefMsgType(372)=" + fix::or_dash(m.get(372)) +
                                " RefSeqNum(45)=" + fix::or_dash(m.get(45)));
                    g_stop.store(true);
                }
            },
            [&] { return g_stop.load() || std::chrono::steady_clock::now() > deadline; });

        logs::info("shutting down; sending Logout...");
        s.logout();
        s.close();
    }
    catch (const fix::LogonError& e)
    {
        logs::error(std::string("logon failed: ") + e.what());
        return 1;
    }
    catch (const std::exception& e)
    {
        logs::error(e.what());
        return 1;
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv)
{
    std::string config_path, symbol, side_arg, qty, clordid;
    bool send = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto val = [&](const char* name) -> std::string {
            if (i + 1 >= argc) { std::cerr << name << " requires a value\n"; std::exit(2); }
            return argv[++i];
        };
        if (arg == "--config") config_path = val("--config");
        else if (arg == "--symbol") symbol = val("--symbol");
        else if (arg == "--side") side_arg = val("--side");
        else if (arg == "--qty") qty = val("--qty");
        else if (arg == "--clordid") clordid = val("--clordid");
        else if (arg == "--send") send = true;
        else if (arg == "-h" || arg == "--help") { usage(argv[0]); return 0; }
        else { std::cerr << "unknown option: " << arg << "\n"; usage(argv[0]); return 2; }
    }

    if (config_path.empty()) { logs::error("--config PATH is required"); usage(argv[0]); return 2; }
    if (symbol.empty()) { logs::error("--symbol is required"); return 2; }

    std::string side;
    if (side_arg == "buy") side = "1";
    else if (side_arg == "sell") side = "2";
    else { logs::error("--side must be buy or sell"); return 2; }

    auto positive = [](const std::string& s) -> bool {
        try { return std::stod(s) > 0.0; } catch (const std::exception&) { return false; }
    };
    if (qty.empty() || !positive(qty)) { logs::error("--qty must be a number > 0"); return 2; }

    fix::SessionConfig cfg;
    try
    {
        std::ifstream f(config_path);
        if (!f) { logs::error("cannot open config file: " + config_path); return 2; }
        const nlohmann::json j = nlohmann::json::parse(f, /*cb=*/nullptr,
                                                       /*allow_exceptions=*/true,
                                                       /*ignore_comments=*/true);
        if (!j.is_object()) { logs::error("config must be a JSON object"); return 2; }
        const nlohmann::json& secret = req_obj(j, "secret");
        const nlohmann::json& oe = req_obj(j, "oe");
        cfg.sender_comp_id = req_string(j, "sender");    // shared: one SenderCompID
        cfg.target_comp_id = req_string(oe, "target");
        cfg.host = req_string(j, "host");                // shared host; used by the live send path
        if (oe.contains("host") && !oe.at("host").is_null())
            cfg.host = req_string(oe, "host");           // optional per-session host override
        cfg.port = req_string(oe, "port");               // used only by the live send path
        cfg.api_key = req_string(secret, "api_key");     //   "
        cfg.hmac_secret = req_string(secret, "hmac_secret");  //   "
    }
    catch (const nlohmann::json::exception& e)
    {
        logs::error("invalid config JSON in " + config_path + ": " + e.what());
        return 2;
    }
    catch (const std::exception& e)
    {
        logs::error(e.what());
        return 2;
    }

    const fix::NewOrder order{clordid.empty() ? gen_clordid() : clordid, symbol, side, qty};

    // Marshal and display the wire message (always).
    fix::Session s(cfg);
    logs::info("marshalled New Order Single (market " + side_arg + " " + qty + " " + symbol + "):");
    std::printf("%s\n", logs::humanize(s.build_order(order)).c_str());
    std::fflush(stdout);

    if (send)
        return run_live_order(cfg, order);

    logs::info("dry run: order not sent (pass --send to transmit)");
    return 0;
}
