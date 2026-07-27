// Selini FIX logon signature (spec v1.5 "Creating a Signature"), matching
// cpp/src/common/fix_auth.hpp:
//   preimage = SendingTime(52) SOH MsgSeqNum(34) SOH SenderCompID(49) SOH TargetCompID(56)
//   RawData(96) = base64url( HMAC-SHA256(hmac_secret, preimage) )
// SendingTime here must be byte-identical to tag 52 on the wire.
package fixclient

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"strings"
)

// Sign returns the URL-safe base64 (with '=' padding, per the spec v1.5 sample)
// HMAC-SHA256 over the SOH-joined logon fields.
func Sign(secret, sendingTime, seqNum, sender, target string) string {
	preimage := strings.Join([]string{sendingTime, seqNum, sender, target}, "\x01")
	mac := hmac.New(sha256.New, []byte(secret))
	mac.Write([]byte(preimage))
	return base64.URLEncoding.EncodeToString(mac.Sum(nil))
}
