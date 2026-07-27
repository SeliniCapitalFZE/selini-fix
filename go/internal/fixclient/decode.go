// Decoders for inbound application messages, ported field-for-field from the C++
// samples. Every decoder works off the RAW wire bytes (parsed into ordered
// tag/value pairs), exactly like the C++ walks the received frame — so the book
// ladder's grouped 269/270/271 entries stay in wire order regardless of anything
// the FIX engine does internally.
package fixclient

import (
	"bytes"
	"fmt"
	"strconv"
)

type field struct {
	tag int
	val string
}

// parseFields splits a raw SOH-delimited FIX frame into ordered tag/value pairs.
func parseFields(raw []byte) []field {
	parts := bytes.Split(raw, []byte{0x01})
	fs := make([]field, 0, len(parts))
	for _, p := range parts {
		if len(p) == 0 {
			continue
		}
		eq := bytes.IndexByte(p, '=')
		if eq < 0 {
			continue
		}
		tag, err := strconv.Atoi(string(p[:eq]))
		if err != nil {
			continue
		}
		fs = append(fs, field{tag: tag, val: string(p[eq+1:])})
	}
	return fs
}

// firstVal returns the first occurrence of a tag (like fix::Message::get).
func firstVal(fs []field, tag int) string {
	for _, f := range fs {
		if f.tag == tag {
			return f.val
		}
	}
	return ""
}

func msgType(fs []field) string { return firstVal(fs, 35) }

func parseFloat(s string) float64 {
	if s == "" {
		return 0
	}
	f, err := strconv.ParseFloat(s, 64)
	if err != nil {
		return 0
	}
	return f
}

// --- enum label maps (mirror the C++ helpers) ---

func execType(v string) string {
	switch v {
	case "0":
		return "New"
	case "4":
		return "Canceled"
	case "8":
		return "Rejected"
	case "A":
		return "PendingNew"
	case "F":
		return "Trade"
	}
	return "?"
}

func ordStatus(v string) string {
	switch v {
	case "0":
		return "New"
	case "1":
		return "PartiallyFilled"
	case "2":
		return "Filled"
	case "4":
		return "Canceled"
	case "8":
		return "Rejected"
	}
	return "?"
}

func sideName(v string) string {
	switch v {
	case "1":
		return "Buy"
	case "2":
		return "Sell"
	}
	return "?"
}

func isSessionType(mt string) bool {
	switch mt {
	case "0", "1", "2", "3", "4", "5", "A":
		return true
	}
	return false
}

// --- market data book (md_client [SNAP]/[INCR]) ---

type level struct {
	px float64
	sz float64
}

// printBook renders a MarketDataSnapshot (35=W -> SNAP) / IncrementalRefresh
// (35=X -> INCR) exactly like md_main.cpp print_book.
func printBook(fs []field) {
	kind := "SNAP"
	if msgType(fs) == "X" {
		kind = "INCR"
	}

	var symbol, sendingTime string
	var bids, asks []level
	side := byte('?')
	for _, f := range fs {
		switch f.tag {
		case 55:
			symbol = f.val
		case 52:
			sendingTime = f.val
		case 269:
			if f.val == "" {
				side = '?'
			} else {
				side = f.val[0]
			}
		case 270:
			lvl := level{px: parseFloat(f.val)}
			if side == '0' {
				bids = append(bids, lvl)
			} else if side == '1' {
				asks = append(asks, lvl)
			}
		case 271:
			if side == '0' && len(bids) > 0 {
				bids[len(bids)-1].sz = parseFloat(f.val)
			} else if side == '1' && len(asks) > 0 {
				asks[len(asks)-1].sz = parseFloat(f.val)
			}
		}
	}

	if len(bids) == 0 && len(asks) == 0 {
		fmt.Printf("[%s] %-10s (empty book) @ %s\n", kind, symbol, sendingTime)
		return
	}

	var bestBidPx, bestBidSz, bestAskPx, bestAskSz float64
	if len(bids) > 0 {
		bestBidPx, bestBidSz = bids[0].px, bids[0].sz
	}
	if len(asks) > 0 {
		bestAskPx, bestAskSz = asks[0].px, asks[0].sz
	}

	fmt.Printf("[%s] %-10s bid %12.2f x %-10.6g  |  ask %12.2f x %-10.6g  @ %s\n",
		kind, symbol, bestBidPx, bestBidSz, bestAskPx, bestAskSz, sendingTime)
	fmt.Printf("        %12s %-12s   |   %-12s %-12s\n", "BID px", "size", "ASK px", "size")

	rows := len(bids)
	if len(asks) > rows {
		rows = len(asks)
	}
	for i := 0; i < rows; i++ {
		left := "                         " // 25-space default (matches C++)
		if i < len(bids) {
			left = fmt.Sprintf("%12.2f %-12.6g", bids[i].px, bids[i].sz)
		}
		right := ""
		if i < len(asks) {
			right = fmt.Sprintf("%-12.2f %-12.6g", asks[i].px, asks[i].sz)
		}
		fmt.Printf("        %s   |   %s\n", left, right)
	}
}

// --- drop copy (dc_client [COPY]) ---

func printExecReport(fs []field) {
	et := firstVal(fs, 150)
	s := "ExecReport execType=" + execType(et) +
		" ordStatus=" + ordStatus(firstVal(fs, 39)) +
		" " + firstVal(fs, 55) + " " + sideName(firstVal(fs, 54)) +
		" ClOrdID=" + firstVal(fs, 11) + " OrderID=" + firstVal(fs, 37) +
		" ExecID=" + firstVal(fs, 17)
	s += " cumQty=" + firstVal(fs, 14) + " avgPx=" + firstVal(fs, 6) +
		" leaves=" + firstVal(fs, 151) +
		" lastQty=" + firstVal(fs, 32) + " lastPx=" + firstVal(fs, 31)
	if firstVal(fs, 39) == "8" { // Rejected
		s += " " + rejectReason(fs)
	}
	Copy(s)
}

func printTradeCapture(fs []field) {
	s := "TradeCapture TradeReportID=" + firstVal(fs, 571) +
		" ExecID=" + firstVal(fs, 17) + " " + firstVal(fs, 55) +
		" " + sideName(firstVal(fs, 54)) +
		" qty=" + firstVal(fs, 32) + " px=" + firstVal(fs, 31) +
		" OrderID=" + firstVal(fs, 37) + " ClOrdID=" + firstVal(fs, 11) +
		" @ " + firstVal(fs, 60)
	Copy(s)
}

// --- order entry execution report (oe_client) ---

func isTerminal(fs []field) bool {
	s := firstVal(fs, 39)
	return s == "2" || s == "4" || s == "8"
}

// rejectReason reports the reject via OrdRejReason(103).
func rejectReason(fs []field) string {
	if code := firstVal(fs, 103); code != "" {
		return "OrdRejReason(103)=" + code
	}
	return "OrdRejReason(103) not provided"
}

func orDash(v string) string {
	if v == "" {
		return "-"
	}
	return v
}

func printReport(fs []field) {
	status := firstVal(fs, 39)
	if status == "8" {
		Error("order REJECTED (ClOrdID=" + firstVal(fs, 11) + "): " + rejectReason(fs))
		return
	}
	s := "order " + ordStatus(status) + " ClOrdID=" + firstVal(fs, 11) +
		" OrderID=" + firstVal(fs, 37) + " " + firstVal(fs, 55)
	if status == "2" {
		s += " fillQty=" + firstVal(fs, 14) + " px=" + firstVal(fs, 6)
	}
	Info(s)
}

// --- per-binary inbound dispatchers (called from the session Log with raw bytes) ---

// HandleMarketData routes W/X snapshots to the book printer and a Y reject to the
// error log (then stops the client), mirroring md_main.cpp.
func HandleMarketData(c *Client, raw []byte) {
	fs := parseFields(raw)
	switch msgType(fs) {
	case "W", "X":
		printBook(fs)
	case "Y":
		Error("market data request REJECTED: MDReqID=" + firstVal(fs, 262))
		c.Finish()
	}
}

// HandleDropCopy decodes Execution Report (8) / Trade Capture Report (AE); any
// other non-session message type is noted, mirroring dc_main.cpp.
func HandleDropCopy(raw []byte) {
	fs := parseFields(raw)
	switch mt := msgType(fs); mt {
	case "8":
		printExecReport(fs)
	case "AE":
		printTradeCapture(fs)
	default:
		if !isSessionType(mt) {
			Info("received message type 35=" + mt + " (no decoder)")
		}
	}
}

// HandleExecution prints Execution Reports and stops on a terminal status, or logs
// a session Reject (35=3) and stops, mirroring oe_main.cpp run_live_order.
func HandleExecution(c *Client, raw []byte) {
	fs := parseFields(raw)
	switch msgType(fs) {
	case "8":
		printReport(fs)
		if isTerminal(fs) {
			c.Finish()
		}
	case "3": // session-level Reject
		Error("order rejected (35=3): SessionRejectReason(373)=" + orDash(firstVal(fs, 373)) +
			" RefTagID(371)=" + orDash(firstVal(fs, 371)) +
			" RefMsgType(372)=" + orDash(firstVal(fs, 372)) +
			" RefSeqNum(45)=" + orDash(firstVal(fs, 45)))
		c.Finish()
	}
}
