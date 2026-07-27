// FIX session wiring on top of github.com/quickfixgo/quickfix. This is the Go
// equivalent of cpp/src/common/fix_session.hpp: it configures a plaintext FIX 4.4
// initiator, injects the HMAC logon (spec v1.5), logs the exact wire bytes of
// every message, and exposes small helpers the three mains use.
//
// Design notes:
//   - A custom quickfix.Log renders [SEND]/[RECV] from the true wire bytes and
//     also feeds each inbound frame to the client's OnRecv decoder — so decoding
//     never depends on how the engine orders rebuilt messages.
//   - The HMAC signature is set in ToAdmin, which quickfix calls after tags 52
//     (SendingTime) and 34 (MsgSeqNum) are stamped on the Logon header.
//   - MemoryStore + this custom Log mean no files, no cgo, no sql/mongo compiled.
package fixclient

import (
	"strconv"
	"sync"
	"time"

	"github.com/quickfixgo/quickfix"
)

// ConnectDeadline bounds startup: how long a main waits for a successful logon
// before giving up. SocketTimeout below bounds each TCP dial (the C++ clients use
// a 5s connect timeout); this covers dial + logon so the client never hangs.
const ConnectDeadline = 15 * time.Second

// Order is a market New Order Single to marshal/send (enum fields hold the FIX values).
type Order struct {
	ClOrdID string // 11
	Symbol  string // 55
	Side    string // 54: "1"=Buy, "2"=Sell
	Qty     string // 38
}

// Client wraps a single-session quickfix initiator.
type Client struct {
	cfg       Config
	initiator *quickfix.Initiator

	// OnRecv, if set before Start, receives the raw bytes of every inbound
	// message (for decoding). Set once, before Start — safe against the read in
	// the engine's session goroutine.
	OnRecv func([]byte)

	mu        sync.Mutex
	sessionID quickfix.SessionID

	loggedOnCh   chan struct{}
	loggedOnOnce sync.Once
	doneCh       chan struct{}
	doneOnce     sync.Once
}

// NewClient builds the settings + initiator for cfg's session (memory store, custom log).
func NewClient(cfg Config) (*Client, error) {
	c := &Client{
		cfg:        cfg,
		loggedOnCh: make(chan struct{}),
		doneCh:     make(chan struct{}),
	}
	settings, err := buildSettings(cfg)
	if err != nil {
		return nil, err
	}
	init, err := quickfix.NewInitiator(&application{c: c}, quickfix.NewMemoryStoreFactory(), settings, &logFactory{c: c})
	if err != nil {
		return nil, err
	}
	c.initiator = init
	return c, nil
}

func buildSettings(cfg Config) (*quickfix.Settings, error) {
	s := quickfix.NewSettings()

	g := s.GlobalSettings()
	g.Set("ConnectionType", "initiator")
	g.Set("ReconnectInterval", "30")
	g.Set("ResetOnLogon", "Y")          // send 141=Y and reset seq each logon (matches C++)
	g.Set("TimeStampPrecision", "MILLIS") // millisecond SendingTime (tag 52)
	g.Set("SocketTimeout", "5")          // 5s TCP dial budget (mirrors the C++ connect timeout)
	g.Set("StartTime", "00:00:00")
	g.Set("EndTime", "00:00:00") // 00:00:00 == 00:00:00 -> a 24/7 session

	ss := quickfix.NewSessionSettings()
	ss.Set("BeginString", "FIX.4.4")
	ss.Set("SenderCompID", cfg.Sender)
	ss.Set("TargetCompID", cfg.Target)
	ss.Set("SocketConnectHost", cfg.Host)
	ss.Set("SocketConnectPort", cfg.Port)
	ss.Set("HeartBtInt", "30")
	if _, err := s.AddSession(ss); err != nil {
		return nil, err
	}
	return s, nil
}

func (c *Client) Start() error { return c.initiator.Start() }
func (c *Client) Stop()        { c.initiator.Stop() } // sends Logout on active sessions

// Done is closed when a terminal condition is reached (md reject / oe terminal).
func (c *Client) Done() <-chan struct{} { return c.doneCh }
func (c *Client) Finish()               { c.doneOnce.Do(func() { close(c.doneCh) }) }

// WaitLoggedOn blocks until logon succeeds or d elapses.
func (c *Client) WaitLoggedOn(d time.Duration) bool {
	select {
	case <-c.loggedOnCh:
		return true
	case <-time.After(d):
		return false
	}
}

func (c *Client) sid() quickfix.SessionID {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.sessionID
}

// SendMarketDataRequest sends a MarketDataRequest (35=V). sub_type: 1=subscribe,
// 2=unsubscribe. depth -> tag 264 (0=full book, 1=top, N=best N tiers, max 7).
func (c *Client) SendMarketDataRequest(symbol string, depth, subType int) error {
	msg := quickfix.NewMessage()
	msg.Header.SetString(quickfix.Tag(35), "V")
	msg.Body.SetString(quickfix.Tag(262), "0") // spec: 0 (ignored)
	msg.Body.SetString(quickfix.Tag(263), strconv.Itoa(subType))
	msg.Body.SetString(quickfix.Tag(264), strconv.Itoa(depth))
	msg.Body.SetString(quickfix.Tag(265), "0") // full refresh

	entryTypes := quickfix.NewRepeatingGroup(quickfix.Tag(267),
		quickfix.GroupTemplate{quickfix.GroupElement(quickfix.Tag(269))})
	entryTypes.Add().SetString(quickfix.Tag(269), "0") // Bid
	entryTypes.Add().SetString(quickfix.Tag(269), "1") // Offer
	msg.Body.SetGroup(entryTypes)

	relatedSym := quickfix.NewRepeatingGroup(quickfix.Tag(146),
		quickfix.GroupTemplate{quickfix.GroupElement(quickfix.Tag(55))})
	relatedSym.Add().SetString(quickfix.Tag(55), symbol)
	msg.Body.SetGroup(relatedSym)

	return quickfix.SendToTarget(msg, c.sid())
}

// SendOrder sends a New Order Single (35=D) on the live session.
func (c *Client) SendOrder(o Order) error {
	msg := quickfix.NewMessage()
	buildOrderBody(msg, o)
	return quickfix.SendToTarget(msg, c.sid())
}

// buildOrderBody fills the 35=D header msgtype + body per spec v1.5 (doc field
// order). This sample sends market orders only (40=1): Price(44) and
// TimeInForce(59) are omitted per spec ("For Market orders, please leave empty").
func buildOrderBody(msg *quickfix.Message, o Order) {
	msg.Header.SetString(quickfix.Tag(35), "D")
	msg.Body.SetString(quickfix.Tag(11), o.ClOrdID)
	msg.Body.SetString(quickfix.Tag(55), o.Symbol)
	msg.Body.SetString(quickfix.Tag(54), o.Side)
	msg.Body.SetString(quickfix.Tag(40), "1") // Market
	msg.Body.SetString(quickfix.Tag(38), o.Qty)
	msg.Body.SetString(quickfix.Tag(60), utcNowMillis())
}

// MarshalOrder builds a full standalone 35=D frame (header identity + MsgSeqNum=1
// placeholder) and returns it humanized, for oe_client's marshal-only mode. The
// engine computes BodyLength(9) and CheckSum(10) when the message is rendered.
func MarshalOrder(o Order, sender, target string) string {
	msg := quickfix.NewMessage()
	buildOrderBody(msg, o)
	msg.Header.SetString(quickfix.Tag(8), "FIX.4.4")
	msg.Header.SetString(quickfix.Tag(49), sender)
	msg.Header.SetString(quickfix.Tag(56), target)
	msg.Header.SetString(quickfix.Tag(34), "1")
	msg.Header.SetString(quickfix.Tag(52), utcNowMillis())
	return humanize([]byte(msg.String()))
}

func utcNowMillis() string {
	return time.Now().UTC().Format("20060102-15:04:05.000")
}

// --- quickfix.Application: session lifecycle + logon auth injection ---

type application struct{ c *Client }

func (a *application) OnCreate(sessionID quickfix.SessionID) {}

func (a *application) OnLogon(sessionID quickfix.SessionID) {
	a.c.mu.Lock()
	a.c.sessionID = sessionID
	a.c.mu.Unlock()
	a.c.loggedOnOnce.Do(func() { close(a.c.loggedOnCh) })
}

func (a *application) OnLogout(sessionID quickfix.SessionID) {}

// ToAdmin injects the Selini logon credentials/signature onto the outbound Logon.
// quickfix has already stamped SendingTime(52) and MsgSeqNum(34) by this point.
func (a *application) ToAdmin(msg *quickfix.Message, sessionID quickfix.SessionID) {
	mt, err := msg.Header.GetString(quickfix.Tag(35))
	if err != nil || mt != "A" {
		return
	}
	st, _ := msg.Header.GetString(quickfix.Tag(52))
	seq, _ := msg.Header.GetString(quickfix.Tag(34))
	sender, _ := msg.Header.GetString(quickfix.Tag(49))
	target, _ := msg.Header.GetString(quickfix.Tag(56))
	msg.Body.SetString(quickfix.Tag(98), "0") // EncryptMethod=None (validator requires 0 if present)
	msg.Body.SetString(quickfix.Tag(554), a.c.cfg.APIKey)
	msg.Body.SetString(quickfix.Tag(96), Sign(a.c.cfg.HMACSecret, st, seq, sender, target))
}

func (a *application) FromAdmin(msg *quickfix.Message, sessionID quickfix.SessionID) quickfix.MessageRejectError {
	return nil
}
func (a *application) ToApp(msg *quickfix.Message, sessionID quickfix.SessionID) error { return nil }
func (a *application) FromApp(msg *quickfix.Message, sessionID quickfix.SessionID) quickfix.MessageRejectError {
	return nil
}

// --- quickfix.Log: [SEND]/[RECV] from the exact wire bytes, plus decode feed ---

type logFactory struct{ c *Client }

func (f *logFactory) Create() (quickfix.Log, error) { return &tagLogger{c: f.c}, nil }
func (f *logFactory) CreateSessionLog(sessionID quickfix.SessionID) (quickfix.Log, error) {
	return &tagLogger{c: f.c}, nil
}

type tagLogger struct{ c *Client }

func (l *tagLogger) OnIncoming(b []byte) {
	logRecv(b)
	if l.c.OnRecv != nil {
		l.c.OnRecv(b)
	}
}
func (l *tagLogger) OnOutgoing(b []byte)                       { logSend(b) }
func (l *tagLogger) OnEvent(string)                            {} // suppress engine chatter
func (l *tagLogger) OnEventf(string, ...interface{})          {}
