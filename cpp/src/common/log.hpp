// Tagged line logging shared by the sample clients. One ordered stream on
// stdout, one line (or block, for [SNAP]) per event:
//   [INFO]   connection lifecycle
//   [SEND]   outbound FIX message, raw (the SOH delimiter shown as '|')
//   [RECV]   inbound FIX message, raw (the SOH delimiter shown as '|')
//   [SNAP]   decoded market-data snapshot / book ladder (md)
//   [COPY]   decoded drop-copy message (dc)
//   [ERROR]  failures
#pragma once

#include <cstdio>
#include <string>
#include <string_view>

namespace logs
{

/// Render a raw FIX frame on one readable line: the SOH (0x01) field delimiter
/// is non-printable, so swap it for '|'.
inline std::string humanize(std::string_view frame)
{
    std::string out(frame);
    for (char& c : out)
        if (c == '\x01')
            c = '|';
    return out;
}

inline void line(const char* tag, const std::string& msg)
{
    std::printf("%s %s\n", tag, msg.c_str());
    std::fflush(stdout);
}

inline void info(const std::string& msg) { line("[INFO]", msg); }
inline void error(const std::string& msg) { line("[ERROR]", msg); }
inline void copy(const std::string& msg) { line("[COPY]", msg); }
inline void send(std::string_view frame) { line("[SEND]", humanize(frame)); }
inline void recv(std::string_view frame) { line("[RECV]", humanize(frame)); }

}  // namespace logs
