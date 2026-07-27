// dc - connect to Selini's FIX Drop Copy gateway, log on, and log every
// received message. Read-only: drop copy just streams Execution Reports (35=8)
// and Trade Capture Reports (35=AE) for the account, so there is nothing to
// subscribe to and nothing to send. Config (incl. credentials) from JSON; see
// config.example.json. Per spec v1.5 the Drop Copy endpoint is a separate
// host/port reached with its own TargetCompID; the dropcopy config object's
// optional "host" key overrides the shared root host for this session.
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#include "common/fix_session.hpp"
#include "common/log.hpp"

namespace
{
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

void usage(const char* prog)
{
    std::cerr <<
        "Usage: " << prog << " --config PATH\n"
        "  Connect to the Drop Copy gateway, log on, and log every received\n"
        "  message (Execution Report 35=8, Trade Capture Report 35=AE). Read-only.\n\n"
        "  --config PATH    JSON config file, required (see config.example.json)\n"
        "  -h, --help       this help\n\n"
        "Config (all required): root { host, sender, secret{api_key, hmac_secret},\n"
        "                              dropcopy{port, target [, host]} }\n";
}

/// Read a required string from the config; numbers are accepted (e.g. port).
std::string req_string(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || j.at(key).is_null())
        throw std::runtime_error(std::string("config key \"") + key + "\" is required");
    const auto& v = j.at(key);
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_number())
        return v.dump();  // e.g. port given as 9080 rather than "9080"
    throw std::runtime_error(std::string("config key \"") + key + "\" must be a string");
}

/// Fetch a required nested object (e.g. "secret", "dropcopy") from the config root.
const nlohmann::json& req_obj(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || !j.at(key).is_object())
        throw std::runtime_error(std::string("config object \"") + key + "\" is required");
    return j.at(key);
}

// --- Drop Copy message decoding. The raw wire frame is already emitted as
// [RECV] by the session layer; these add a concise decoded [COPY] view of the
// two Drop Copy message types (spec v1.5 Drop Copy section). ---

// Spec v1.5 ExecType value set (0, 4, 8, A, F).
const char* exec_type(const std::string& v)  // tag 150
{
    if (v == "0") return "New";
    if (v == "4") return "Canceled";
    if (v == "8") return "Rejected";
    if (v == "A") return "PendingNew";
    if (v == "F") return "Trade";
    return "?";
}

const char* ord_status(const std::string& v)  // tag 39
{
    if (v == "0") return "New";
    if (v == "1") return "PartiallyFilled";
    if (v == "2") return "Filled";
    if (v == "4") return "Canceled";
    if (v == "8") return "Rejected";
    return "?";
}

const char* side_name(const std::string& v)  // tag 54
{
    if (v == "1") return "Buy";
    if (v == "2") return "Sell";
    return "?";
}

/// The reject reason, from OrdRejReason(103).
std::string reject_reason(const fix::Message& m)
{
    const std::string code = m.get(103);
    return code.empty() ? "OrdRejReason(103) not provided" : "OrdRejReason(103)=" + code;
}

// Execution Report (35=8) copied to the drop-copy session; fields per the spec
// v1.5 Drop Copy Execution Report table.
void print_exec_report(const fix::Message& m)
{
    const std::string et = m.get(150);
    std::string s = "ExecReport execType=" + std::string(exec_type(et)) +
                    " ordStatus=" + ord_status(m.get(39)) +
                    " " + m.get(55) + " " + side_name(m.get(54)) +
                    " ClOrdID=" + m.get(11) + " OrderID=" + m.get(37) +
                    " ExecID=" + m.get(17);
    s += " cumQty=" + m.get(14) + " avgPx=" + m.get(6) +
         " leaves=" + m.get(151) +
         " lastQty=" + m.get(32) + " lastPx=" + m.get(31);
    if (m.get(39) == "8")  // Rejected
        s += " " + reject_reason(m);
    logs::copy(s);
}

// Trade Capture Report (35=AE): one reported trade (552 NoSides is always 1).
void print_trade_capture(const fix::Message& m)
{
    const std::string s = "TradeCapture TradeReportID=" + m.get(571) +
                          " ExecID=" + m.get(17) + " " + m.get(55) +
                          " " + side_name(m.get(54)) +
                          " qty=" + m.get(32) + " px=" + m.get(31) +
                          " OrderID=" + m.get(37) + " ClOrdID=" + m.get(11) +
                          " @ " + m.get(60);
    logs::copy(s);
}
}  // namespace

int main(int argc, char** argv)
{
    std::string config_path;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--config")
        {
            if (i + 1 >= argc) { std::cerr << "--config requires a value\n"; return 2; }
            config_path = argv[++i];
        }
        else if (arg == "-h" || arg == "--help") { usage(argv[0]); return 0; }
        else { std::cerr << "unknown option: " << arg << "\n"; usage(argv[0]); return 2; }
    }
    if (config_path.empty()) { std::cerr << "error: --config PATH is required\n"; usage(argv[0]); return 2; }

    fix::SessionConfig cfg;
    try
    {
        std::ifstream f(config_path);
        if (!f)
        {
            logs::error("cannot open config file: " + config_path);
            return 2;
        }
        const nlohmann::json j = nlohmann::json::parse(f, /*cb=*/nullptr,
                                                       /*allow_exceptions=*/true,
                                                       /*ignore_comments=*/true);
        if (!j.is_object())
        {
            logs::error("config must be a JSON object");
            return 2;
        }

        const nlohmann::json& secret = req_obj(j, "secret");
        const nlohmann::json& dc = req_obj(j, "dropcopy");
        cfg.host = req_string(j, "host");            // shared root host
        if (dc.contains("host") && !dc.at("host").is_null())
            cfg.host = req_string(dc, "host");       // optional per-session host override
        cfg.sender_comp_id = req_string(j, "sender");  // shared: one SenderCompID
        cfg.port = req_string(dc, "port");           // Drop Copy port (9080)
        cfg.target_comp_id = req_string(dc, "target");
        cfg.api_key = req_string(secret, "api_key");
        cfg.hmac_secret = req_string(secret, "hmac_secret");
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

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    try
    {
        fix::Session s(cfg);
        logs::info("connecting to " + cfg.host + ":" + cfg.port + " as " + cfg.sender_comp_id +
                   " -> " + cfg.target_comp_id + " (drop copy) ...");
        s.connect();
        s.logon();  // resets sequence numbers (ResetSeqNumFlag=Y): fresh drop-copy stream on each run
        logs::info("logged on; listening for drop-copy messages (Ctrl-C to stop)");

        s.run(
            [&](const fix::Message& m) {
                if (m.msg_type == "8")         // Execution Report
                    print_exec_report(m);
                else if (m.msg_type == "AE")   // Trade Capture Report
                    print_trade_capture(m);
                else                            // anything else still shows as raw [RECV]
                    logs::info("received message type 35=" + m.msg_type + " (no decoder)");
            },
            [] { return g_stop.load(); });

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
