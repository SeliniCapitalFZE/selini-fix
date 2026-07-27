"""Shared FIX client layer for the Selini Python sample clients.

Built on the `quickfix` PyPI package (the SWIG binding to the C++ QuickFIX engine).
It configures a plaintext FIX 4.4 initiator, injects the Selini HMAC logon (spec v1.5),
logs the wire messages, and exposes small helpers used by md.py / oe.py / dc.py.

Behavior and log format match the C++/Go samples: one stdout stream, one line per
event -- [INFO] [SEND] [RECV] [ERROR], plus [SNAP] (md book) and [COPY] (dc).

Notes:
  * We log [SEND]/[RECV] and decode from message.toString() in the Application
    callbacks. QuickFIX collapses repeated tags when parsing WITHOUT a data
    dictionary, which would flatten the market-data book, so we load the FIX44
    dictionary that ships with the quickfix package (found at runtime) with lenient
    validation -- repeating groups then survive toString().
  * The HMAC signature is set in toAdmin, after QuickFIX has stamped SendingTime(52)
    and MsgSeqNum(34); we read them back off the wire string and sign exactly that.
  * MemoryStore + no log factory means no files are written.
"""

import atexit
import base64
import hashlib
import hmac
import json
import os
import re
import signal
import sys
import tempfile
import threading
from dataclasses import dataclass
from datetime import datetime, timezone

import quickfix

# Loading the quickfix extension resets SIGINT to SIG_DFL at the C level, so Ctrl-C would
# kill the process before the scripts can log out. Re-arm the handler Python believes is
# installed (main thread only).
try:
    signal.signal(signal.SIGINT, signal.getsignal(signal.SIGINT) or signal.default_int_handler)
except (TypeError, ValueError):
    pass

# Startup budget: how long to wait for a successful logon before giving up.
# (QuickFIX has no per-dial timeout knob; it retries on ReconnectInterval, so this
# logon deadline is what prevents the client from hanging.)
CONNECT_DEADLINE = 15  # seconds


# --------------------------------------------------------------------------- config

class ConfigError(Exception):
    """Raised for a missing/invalid config key; the scripts map it to exit code 2."""


@dataclass
class Config:
    host: str
    sender: str
    api_key: str
    hmac_secret: str
    port: str = ""
    target: str = ""
    symbol: str = ""  # md only
    depth: int = 0    # md only


def _parse_root(path):
    try:
        with open(path) as f:
            root = json.load(f)
    except OSError:
        raise ConfigError("cannot open config file: " + path)
    except json.JSONDecodeError as e:
        raise ConfigError("invalid config JSON in " + path + ": " + str(e))
    if not isinstance(root, dict):
        raise ConfigError("config must be a JSON object")
    return root


def _req_string(d, key):
    if key not in d or d[key] is None:
        raise ConfigError('config key "' + key + '" is required')
    v = d[key]
    if isinstance(v, bool):
        raise ConfigError('config key "' + key + '" must be a string')
    if isinstance(v, str):
        return v
    if isinstance(v, (int, float)):  # e.g. a port given as 9001 rather than "9001"
        return str(v)
    raise ConfigError('config key "' + key + '" must be a string')


def _req_object(d, key):
    if key not in d or not isinstance(d[key], dict):
        raise ConfigError('config object "' + key + '" is required')
    return d[key]


def _opt_string(d, key):
    """Optional string key; returns "" when absent."""
    if key not in d or d[key] is None:
        return ""
    return _req_string(d, key)


def _req_int(d, key):
    if key not in d or d[key] is None:
        raise ConfigError('config key "' + key + '" is required')
    v = d[key]
    if isinstance(v, bool) or not isinstance(v, int):
        raise ConfigError('config key "' + key + '" must be an integer')
    return v


def _load_base(root):
    host = _req_string(root, "host")
    sender = _req_string(root, "sender")
    secret = _req_object(root, "secret")
    return Config(
        host=host,
        sender=sender,
        api_key=_req_string(secret, "api_key"),
        hmac_secret=_req_string(secret, "hmac_secret"),
    )


def load_md(path):
    """root + md{port, target, symbol, depth}; optional "host" overrides root."""
    root = _parse_root(path)
    cfg = _load_base(root)
    md = _req_object(root, "md")
    cfg.host = _opt_string(md, "host") or cfg.host  # per-session host override
    cfg.port = _req_string(md, "port")
    cfg.target = _req_string(md, "target")
    cfg.symbol = _req_string(md, "symbol")
    cfg.depth = _req_int(md, "depth")
    return cfg


def load_oe(path):
    """root + oe{port, target}; optional "host" overrides root."""
    root = _parse_root(path)
    cfg = _load_base(root)
    oe = _req_object(root, "oe")
    cfg.host = _opt_string(oe, "host") or cfg.host  # per-session host override
    cfg.port = _req_string(oe, "port")
    cfg.target = _req_string(oe, "target")
    return cfg


def load_dc(path):
    """root + dropcopy{port, target}; optional "host" overrides root."""
    root = _parse_root(path)
    cfg = _load_base(root)
    dc = _req_object(root, "dropcopy")
    cfg.host = _opt_string(dc, "host") or cfg.host  # per-session host override
    cfg.port = _req_string(dc, "port")
    cfg.target = _req_string(dc, "target")
    return cfg


# ----------------------------------------------------------------------------- auth

def sign(secret, sending_time, seq_num, sender, target):
    """Selini logon signature (spec v1.5): HMAC-SHA256 over the SOH-joined
    SendingTime, MsgSeqNum, SenderCompID, TargetCompID, URL-safe base64 with '='
    padding (per the spec sample)."""
    preimage = "\x01".join([sending_time, seq_num, sender, target]).encode()
    mac = hmac.new(secret.encode(), preimage, hashlib.sha256).digest()
    return base64.urlsafe_b64encode(mac).decode()


# -------------------------------------------------------------------------- logging

def _line(tag, msg):
    print(tag + " " + msg, flush=True)


def info(msg):
    _line("[INFO]", msg)


def error(msg):
    _line("[ERROR]", msg)


def copy(msg):
    _line("[COPY]", msg)


def humanize(s):
    """Render a raw FIX frame readable: SOH (0x01) -> '|'."""
    return s.replace("\x01", "|")


def log_send(s):
    _line("[SEND]", humanize(s))


def log_recv(s):
    _line("[RECV]", humanize(s))


# --------------------------------------------------------------------------- decode

def parse_fields(raw):
    """Split a raw SOH-delimited FIX frame into ordered (tag:int, value:str) pairs."""
    out = []
    for part in raw.split("\x01"):
        if not part:
            continue
        eq = part.find("=")
        if eq < 0:
            continue
        tag = part[:eq]
        if not tag.isdigit():
            continue
        out.append((int(tag), part[eq + 1:]))
    return out


def first_val(fs, tag):
    for t, v in fs:
        if t == tag:
            return v
    return ""


def msg_type(fs):
    return first_val(fs, 35)


def _parse_float(s):
    if not s:
        return 0.0
    try:
        return float(s)
    except ValueError:
        return 0.0


def _exec_type(v):
    return {"0": "New", "4": "Canceled", "8": "Rejected", "A": "PendingNew",
            "F": "Trade"}.get(v, "?")


def _ord_status(v):
    return {"0": "New", "1": "PartiallyFilled", "2": "Filled", "4": "Canceled",
            "8": "Rejected"}.get(v, "?")


def _side_name(v):
    return {"1": "Buy", "2": "Sell"}.get(v, "?")


def _is_session_type(mt):
    return mt in ("0", "1", "2", "3", "4", "5", "A")


def print_book(fs):
    """MarketDataSnapshot (35=W -> SNAP) / IncrementalRefresh (35=X -> INCR)."""
    kind = "INCR" if msg_type(fs) == "X" else "SNAP"
    symbol = ""
    sending_time = ""
    bids = []  # each [px, sz]
    asks = []
    side = "?"
    for t, v in fs:
        if t == 55:
            symbol = v
        elif t == 52:
            sending_time = v
        elif t == 269:
            side = v[0] if v else "?"
        elif t == 270:
            lvl = [_parse_float(v), 0.0]
            if side == "0":
                bids.append(lvl)
            elif side == "1":
                asks.append(lvl)
        elif t == 271:
            if side == "0" and bids:
                bids[-1][1] = _parse_float(v)
            elif side == "1" and asks:
                asks[-1][1] = _parse_float(v)

    if not bids and not asks:
        print("[%s] %-10s (empty book) @ %s" % (kind, symbol, sending_time), flush=True)
        return

    bbp, bbs = (bids[0][0], bids[0][1]) if bids else (0.0, 0.0)
    bap, bas = (asks[0][0], asks[0][1]) if asks else (0.0, 0.0)
    print("[%s] %-10s bid %12.2f x %-10.6g  |  ask %12.2f x %-10.6g  @ %s"
          % (kind, symbol, bbp, bbs, bap, bas, sending_time), flush=True)
    print("        %12s %-12s   |   %-12s %-12s" % ("BID px", "size", "ASK px", "size"), flush=True)

    rows = max(len(bids), len(asks))
    for i in range(rows):
        left = " " * 25
        if i < len(bids):
            left = "%12.2f %-12.6g" % (bids[i][0], bids[i][1])
        right = ""
        if i < len(asks):
            right = "%-12.2f %-12.6g" % (asks[i][0], asks[i][1])
        print("        %s   |   %s" % (left, right), flush=True)


def print_exec_report(fs):
    """dc Execution Report (35=8) -> [COPY]."""
    et = first_val(fs, 150)
    s = ("ExecReport execType=" + _exec_type(et)
         + " ordStatus=" + _ord_status(first_val(fs, 39))
         + " " + first_val(fs, 55) + " " + _side_name(first_val(fs, 54))
         + " ClOrdID=" + first_val(fs, 11) + " OrderID=" + first_val(fs, 37)
         + " ExecID=" + first_val(fs, 17))
    s += (" cumQty=" + first_val(fs, 14) + " avgPx=" + first_val(fs, 6)
          + " leaves=" + first_val(fs, 151)
          + " lastQty=" + first_val(fs, 32) + " lastPx=" + first_val(fs, 31))
    if first_val(fs, 39) == "8":  # Rejected
        s += " " + _reject_reason(fs)
    copy(s)


def print_trade_capture(fs):
    """dc Trade Capture Report (35=AE) -> [COPY]."""
    s = ("TradeCapture TradeReportID=" + first_val(fs, 571)
         + " ExecID=" + first_val(fs, 17) + " " + first_val(fs, 55)
         + " " + _side_name(first_val(fs, 54))
         + " qty=" + first_val(fs, 32) + " px=" + first_val(fs, 31)
         + " OrderID=" + first_val(fs, 37) + " ClOrdID=" + first_val(fs, 11)
         + " @ " + first_val(fs, 60))
    copy(s)


def _or_dash(v):
    return v if v else "-"


def _reject_reason(fs):
    """Reject reason from OrdRejReason(103)."""
    code = first_val(fs, 103)
    return "OrdRejReason(103)=" + code if code else "OrdRejReason(103) not provided"


def _is_terminal(fs):
    return first_val(fs, 39) in ("2", "4", "8")


def print_report(fs):
    """oe Execution Report (35=8)."""
    status = first_val(fs, 39)
    if status == "8":
        error("order REJECTED (ClOrdID=" + first_val(fs, 11) + "): " + _reject_reason(fs))
        return
    s = ("order " + _ord_status(status) + " ClOrdID=" + first_val(fs, 11)
         + " OrderID=" + first_val(fs, 37) + " " + first_val(fs, 55))
    if status == "2":
        s += " fillQty=" + first_val(fs, 14) + " px=" + first_val(fs, 6)
    info(s)


# --- per-script inbound dispatchers (called with the raw wire string) ---

def handle_market_data(client, raw):
    fs = parse_fields(raw)
    mt = msg_type(fs)
    if mt in ("W", "X"):
        print_book(fs)
    elif mt == "Y":
        error("market data request REJECTED: MDReqID=" + first_val(fs, 262))
        client.finish()


def handle_drop_copy(raw):
    fs = parse_fields(raw)
    mt = msg_type(fs)
    if mt == "8":
        print_exec_report(fs)
    elif mt == "AE":
        print_trade_capture(fs)
    elif not _is_session_type(mt):
        info("received message type 35=" + mt + " (no decoder)")


def handle_execution(client, raw):
    fs = parse_fields(raw)
    mt = msg_type(fs)
    if mt == "8":
        print_report(fs)
        if _is_terminal(fs):
            client.finish()
    elif mt == "3":  # session-level Reject
        error("order rejected (35=3): SessionRejectReason(373)=" + _or_dash(first_val(fs, 373))
              + " RefTagID(371)=" + _or_dash(first_val(fs, 371))
              + " RefMsgType(372)=" + _or_dash(first_val(fs, 372))
              + " RefSeqNum(45)=" + _or_dash(first_val(fs, 45)))
        client.finish()


# -------------------------------------------------------------------------- orders

@dataclass
class Order:
    cl_ord_id: str
    symbol: str
    side: str  # "1"=Buy, "2"=Sell
    qty: str


def _utc_now_millis():
    now = datetime.now(timezone.utc)
    return now.strftime("%Y%m%d-%H:%M:%S.") + ("%03d" % (now.microsecond // 1000))


def _build_order_message(order):
    """Market New Order Single (35=D): 40=1, no Price(44)/TimeInForce(59) per spec."""
    m = quickfix.Message()
    m.getHeader().setField(quickfix.StringField(35, "D"))
    m.setField(quickfix.StringField(11, order.cl_ord_id))
    m.setField(quickfix.StringField(55, order.symbol))
    m.setField(quickfix.StringField(54, order.side))
    m.setField(quickfix.StringField(40, "1"))  # Market
    m.setField(quickfix.StringField(38, order.qty))
    m.setField(quickfix.StringField(60, _utc_now_millis()))
    return m


def marshal_order(order, sender, target):
    """Build a standalone 35=D frame (MsgSeqNum=1 placeholder) and return it
    humanized, for oe.py's marshal-only mode. toString() computes 9/10."""
    m = _build_order_message(order)
    h = m.getHeader()
    h.setField(quickfix.StringField(8, "FIX.4.4"))
    h.setField(quickfix.StringField(49, sender))
    h.setField(quickfix.StringField(56, target))
    h.setField(quickfix.StringField(34, "1"))
    h.setField(quickfix.StringField(52, _utc_now_millis()))
    return humanize(m.toString())


# ------------------------------------------------------------------- session/engine

def _fix44_dict_path():
    """Locate the FIX44.xml that ships with the installed quickfix package."""
    candidates = [
        os.path.join(sys.prefix, "share", "quickfix", "FIX44.xml"),
        os.path.join(os.path.dirname(quickfix.__file__), "spec", "FIX44.xml"),
        os.path.join(os.path.dirname(quickfix.__file__), "FIX44.xml"),
    ]
    for c in candidates:
        if os.path.isfile(c):
            return c
    return ""


def _enum_free_dict(src):
    """Copy FIX44.xml with the <value .../> enum constraints removed, returning its path.

    The dictionary is needed for repeating-group parsing, but its enum checking would
    reject an otherwise valid message whose enumerated tag carries a code outside the
    FIX 4.4 value set -- QuickFIX answers with a session-level Reject and never delivers
    it. Edited as text, not via an XML rewrite: a re-serialized dictionary makes the
    engine crash at process exit. Returns "" if the copy cannot be produced.
    """
    try:
        with open(src) as f:
            xml = f.read()
        lenient = re.sub(r"\s*<value\s+[^>]*/>", "", xml)
        if "<value " in lenient:  # unexpected shape; keep the stock dictionary
            return ""
        tmp = tempfile.NamedTemporaryFile("w", suffix="-FIX44.xml", delete=False)
        try:
            tmp.write(lenient)
        finally:
            tmp.close()
        # QuickFIX reads the file when the initiator is built and never again; keep it
        # for the life of the process and clean up on exit.
        atexit.register(lambda p=tmp.name: os.path.isfile(p) and os.unlink(p))
        return tmp.name
    except OSError:
        return ""


def _build_settings(cfg):
    ddict = _fix44_dict_path()
    if ddict:
        ddict = _enum_free_dict(ddict) or ddict
    lines = [
        "[DEFAULT]",
        "ConnectionType=initiator",
        "ReconnectInterval=30",
        "ResetOnLogon=Y",            # send 141=Y and reset seq each logon (matches C++/Go)
        "StartTime=00:00:00",
        "EndTime=00:00:00",          # 00:00:00 == 00:00:00 -> a 24/7 session
    ]
    if ddict:
        # Load the FIX44 dictionary (enum constraints stripped, see _enum_free_dict) so
        # repeating groups (e.g. the book's 269/270/271 entries) parse as groups rather
        # than as duplicate tags, and accept any extra fields or venue-specific enum
        # values a message may carry instead of rejecting on them.
        lines += [
            "UseDataDictionary=Y",
            "DataDictionary=" + ddict,
            "AllowUnknownMsgFields=Y",
            "ValidateFieldsOutOfOrder=N",
            "ValidateFieldsHaveValues=N",
            "ValidateUserDefinedFields=N",
        ]
    else:
        lines.append("UseDataDictionary=N")
    lines += [
        "",
        "[SESSION]",
        "BeginString=FIX.4.4",
        "SenderCompID=" + cfg.sender,
        "TargetCompID=" + cfg.target,
        "SocketConnectHost=" + cfg.host,
        "SocketConnectPort=" + cfg.port,
        "HeartBtInt=30",
        "",
    ]
    text = "\n".join(lines)

    tmp = tempfile.NamedTemporaryFile("w", suffix=".cfg", delete=False)
    try:
        tmp.write(text)
        tmp.flush()
        tmp.close()
        return quickfix.SessionSettings(tmp.name)
    finally:
        os.unlink(tmp.name)


class _Application(quickfix.Application):
    def __init__(self, client):
        super().__init__()
        self._client = client

    def onCreate(self, sessionID):
        pass

    def onLogon(self, sessionID):
        self._client.session_id = sessionID
        self._client.logged_on.set()

    def onLogout(self, sessionID):
        pass

    def toAdmin(self, message, sessionID):
        fs = parse_fields(message.toString())
        if msg_type(fs) == "A":  # inject Selini logon credentials/signature
            st = first_val(fs, 52)
            seq = first_val(fs, 34)
            sender = first_val(fs, 49)
            target = first_val(fs, 56)
            message.setField(quickfix.StringField(98, "0"))  # EncryptMethod=None
            message.setField(quickfix.StringField(554, self._client.cfg.api_key))
            message.setField(quickfix.StringField(96, sign(
                self._client.cfg.hmac_secret, st, seq, sender, target)))
        log_send(message.toString())

    def fromAdmin(self, message, sessionID):
        log_recv(message.toString())

    def toApp(self, message, sessionID):
        log_send(message.toString())

    def fromApp(self, message, sessionID):
        raw = message.toString()
        log_recv(raw)
        if self._client.on_recv is not None:
            self._client.on_recv(raw)


class Client:
    """Owns a single-session quickfix initiator (memory store, callback logging)."""

    def __init__(self, cfg):
        self.cfg = cfg
        self.on_recv = None            # set by the script before start()
        self.session_id = None
        self.logged_on = threading.Event()
        self.done = threading.Event()

        settings = _build_settings(cfg)
        store = quickfix.MemoryStoreFactory()
        self._app = _Application(self)
        try:
            self._initiator = quickfix.SocketInitiator(self._app, store, settings)
        except (TypeError, NotImplementedError):
            # Some builds require a LogFactory argument; fall back to a screen log.
            self._initiator = quickfix.SocketInitiator(
                self._app, store, settings, quickfix.ScreenLogFactory(settings))

    def start(self):
        self._initiator.start()

    def stop(self):
        self._initiator.stop()  # sends Logout on active sessions

    def wait_logged_on(self, timeout):
        return self.logged_on.wait(timeout)

    def finish(self):
        self.done.set()

    def send_market_data_request(self, symbol, depth, sub_type=1):
        m = quickfix.Message()
        m.getHeader().setField(quickfix.StringField(35, "V"))
        m.setField(quickfix.StringField(262, "0"))  # spec: 0 (ignored)
        m.setField(quickfix.StringField(263, str(sub_type)))
        m.setField(quickfix.StringField(264, str(depth)))
        m.setField(quickfix.StringField(265, "0"))  # full refresh
        for entry_type in ("0", "1"):  # 0=Bid, 1=Offer -> NoMDEntryTypes(267)
            g = quickfix.Group(267, 269)
            g.setField(quickfix.StringField(269, entry_type))
            m.addGroup(g)
        rel = quickfix.Group(146, 55)  # NoRelatedSym(146)
        rel.setField(quickfix.StringField(55, symbol))
        m.addGroup(rel)
        quickfix.Session.sendToTarget(m, self.session_id)

    def send_order(self, order):
        quickfix.Session.sendToTarget(_build_order_message(order), self.session_id)
