// md - connect to Selini's FIX gateway, subscribe to a symbol, and print
// the book. Read-only. Config (incl. credentials) from JSON; see config.example.json.
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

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
        "  Connect, log on, subscribe to the configured symbol, print the book.\n\n"
        "  --config PATH    JSON config file, required (see config.example.json)\n"
        "  -h, --help       this help\n\n"
        "Config (all required): root { host, sender, secret{api_key, hmac_secret},\n"
        "                              md{port, target, symbol, depth [, host]} }\n";
}

/// Fetch a required nested object (e.g. \"secret\", \"md\") from the config root.
const nlohmann::json& req_obj(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || !j.at(key).is_object())
        throw std::runtime_error(std::string("config object \"") + key + "\" is required");
    return j.at(key);
}

/// Read a required string from the config; port accepts a number too.
std::string req_string(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || j.at(key).is_null())
        throw std::runtime_error(std::string("config key \"") + key + "\" is required");
    const auto& v = j.at(key);
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_number())
        return v.dump();  // e.g. port given as 9001 rather than "9001"
    throw std::runtime_error(std::string("config key \"") + key + "\" must be a string");
}

/// Read a required integer from the config.
int req_int(const nlohmann::json& j, const char* key)
{
    if (!j.contains(key) || j.at(key).is_null())
        throw std::runtime_error(std::string("config key \"") + key + "\" is required");
    if (!j.at(key).is_number_integer())
        throw std::runtime_error(std::string("config key \"") + key + "\" must be an integer");
    return j.at(key).get<int>();
}

// Format a MarketDataSnapshot (35=W) / IncrementalRefresh (35=X): top-of-book
// line plus the full ladder. Book = repeating group 268, each entry 269
// MDEntryType (0=Bid, 1=Offer), 270 MDEntryPx, 271 MDEntrySize.
struct Level { double px = 0.0; double sz = 0.0; };

void print_book(const fix::Message& m)
{
    std::string symbol;
    std::string sending_time;
    std::vector<Level> bids;
    std::vector<Level> asks;

    // Walk the flat field list; 269 opens each 268-group entry, 270/271 follow.
    char side = '?';
    for (const auto& [tag, value] : m.fields)
    {
        switch (tag)
        {
            case 55:  // Symbol
                symbol = value;
                break;
            case 52:  // SendingTime (header)
                sending_time = value;
                break;
            case 269:  // MDEntryType
                side = value.empty() ? '?' : value[0];
                break;
            case 270:  // MDEntryPx
            {
                Level lvl;
                lvl.px = value.empty() ? 0.0 : std::stod(value);
                if (side == '0')
                    bids.push_back(lvl);
                else if (side == '1')
                    asks.push_back(lvl);
                break;
            }
            case 271:  // MDEntrySize -> attach to the most recent level on its side
                if (side == '0' && !bids.empty())
                    bids.back().sz = value.empty() ? 0.0 : std::stod(value);
                else if (side == '1' && !asks.empty())
                    asks.back().sz = value.empty() ? 0.0 : std::stod(value);
                break;
            default:
                break;
        }
    }

    // 35=W is a full snapshot; 35=X an incremental refresh (not honored on this
    // recovery-disabled MD session, but tagged distinctly if one ever arrives).
    const char* kind = (m.msg_type == "X") ? "INCR" : "SNAP";
    if (bids.empty() && asks.empty())
    {
        std::printf("[%s] %-10s (empty book) @ %s\n", kind, symbol.c_str(), sending_time.c_str());
        std::fflush(stdout);
        return;
    }

    const double best_bid_px = bids.empty() ? 0.0 : bids.front().px;
    const double best_bid_sz = bids.empty() ? 0.0 : bids.front().sz;
    const double best_ask_px = asks.empty() ? 0.0 : asks.front().px;
    const double best_ask_sz = asks.empty() ? 0.0 : asks.front().sz;

    std::printf("[%s] %-10s bid %12.2f x %-10.6g  |  ask %12.2f x %-10.6g  @ %s\n",
                kind, symbol.c_str(), best_bid_px, best_bid_sz, best_ask_px, best_ask_sz,
                sending_time.c_str());

    std::printf("        %12s %-12s   |   %-12s %-12s\n", "BID px", "size", "ASK px", "size");
    const size_t rows = std::max(bids.size(), asks.size());
    for (size_t i = 0; i < rows; ++i)
    {
        char left[40] = "                         ";
        if (i < bids.size())
            std::snprintf(left, sizeof(left), "%12.2f %-12.6g", bids[i].px, bids[i].sz);
        char right[40] = "";
        if (i < asks.size())
            std::snprintf(right, sizeof(right), "%-12.2f %-12.6g", asks[i].px, asks[i].sz);
        std::printf("        %s   |   %s\n", left, right);
    }
    std::fflush(stdout);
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
    std::string symbol;
    int depth = 0;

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
        const nlohmann::json& md = req_obj(j, "md");
        cfg.host = req_string(j, "host");            // shared root host
        if (md.contains("host") && !md.at("host").is_null())
            cfg.host = req_string(md, "host");       // optional per-session host override
        cfg.sender_comp_id = req_string(j, "sender");  // shared: one SenderCompID
        cfg.port = req_string(md, "port");
        cfg.target_comp_id = req_string(md, "target");
        cfg.api_key = req_string(secret, "api_key");
        cfg.hmac_secret = req_string(secret, "hmac_secret");
        symbol = req_string(md, "symbol");
        depth = req_int(md, "depth");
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

    // Per spec v1.5 tag 264: 0=full book, 1=top, N>1=best N tiers (max 7).
    if (depth < 0 || depth > 7)
    {
        logs::error("\"depth\" must be 0 (full book), 1 (top), or 2-7 (best N tiers) in " + config_path);
        return 2;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    try
    {
        fix::Session s(cfg);
        logs::info("connecting to " + cfg.host + ":" + cfg.port + " as " + cfg.sender_comp_id +
                   " -> " + cfg.target_comp_id + " ...");
        s.connect();
        s.logon();
        logs::info("logged on; subscribing to " + symbol + " (depth " + std::to_string(depth) + ")");
        s.send_md_request(symbol, depth);

        s.run(
            [&](const fix::Message& m) {
                if (m.msg_type == "W" || m.msg_type == "X")
                    print_book(m);
                else if (m.msg_type == "Y")  // MarketDataRequestReject
                {
                    logs::error("market data request REJECTED: MDReqID=" + m.get(262));
                    g_stop.store(true);
                }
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
