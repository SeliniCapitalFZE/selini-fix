// Tagged single-stream logging, matching cpp/src/common/log.hpp. One line per
// event on stdout: [INFO] [SEND] [RECV] [SNAP]/[INCR] [COPY] [ERROR]. The SOH
// (0x01) field delimiter is rendered as '|' on [SEND]/[RECV] lines.
package fixclient

import "fmt"

func logLine(tag, msg string) { fmt.Printf("%s %s\n", tag, msg) }

// Info / Error / Copy mirror logs::info / logs::error / logs::copy.
func Info(msg string)  { logLine("[INFO]", msg) }
func Error(msg string) { logLine("[ERROR]", msg) }
func Copy(msg string)  { logLine("[COPY]", msg) }

// humanize renders a raw FIX frame on one readable line (SOH -> '|').
func humanize(b []byte) string {
	out := make([]byte, len(b))
	for i := 0; i < len(b); i++ {
		if b[i] == 0x01 {
			out[i] = '|'
		} else {
			out[i] = b[i]
		}
	}
	return string(out)
}

func logSend(b []byte) { logLine("[SEND]", humanize(b)) }
func logRecv(b []byte) { logLine("[RECV]", humanize(b)) }
