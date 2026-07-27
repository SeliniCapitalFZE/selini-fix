// Config parsing for the Go sample clients. Mirrors the nested JSON schema used
// by the C++ samples (cpp/config.example.json): shared root keys plus one object
// per session type. Each Load* returns the flattened Config a single binary needs
// (matching how each C++ main reads only its own keys), so e.g. md_client does not
// fail on a missing "oe" block.
package fixclient

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
)

// Config is the flattened view one client needs: shared identity/credentials plus
// the resolved port/target (and, for md, symbol/depth) of its own session block.
type Config struct {
	Host       string
	Sender     string
	APIKey     string
	HMACSecret string

	Port   string // section port
	Target string // section TargetCompID
	Symbol string // md only
	Depth  int    // md only
}

func parseRoot(path string) (map[string]json.RawMessage, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, fmt.Errorf("cannot open config file: %s", path)
	}
	defer f.Close()

	var root map[string]json.RawMessage
	if err := json.NewDecoder(f).Decode(&root); err != nil {
		return nil, fmt.Errorf("invalid config JSON in %s: %v", path, err)
	}
	return root, nil
}

// reqString reads a required string; a JSON number is accepted too (e.g. a port
// given as 9001 rather than "9001"), mirroring the C++ req_string.
func reqString(m map[string]json.RawMessage, key string) (string, error) {
	raw, ok := m[key]
	if !ok || len(raw) == 0 || string(raw) == "null" {
		return "", fmt.Errorf("config key %q is required", key)
	}
	var s string
	if err := json.Unmarshal(raw, &s); err == nil {
		return s, nil
	}
	var n json.Number
	d := json.NewDecoder(bytes.NewReader(raw))
	d.UseNumber()
	if err := d.Decode(&n); err == nil {
		return n.String(), nil
	}
	return "", fmt.Errorf("config key %q must be a string", key)
}

// optString reads an optional string; "" when absent.
func optString(m map[string]json.RawMessage, key string) (string, error) {
	raw, ok := m[key]
	if !ok || len(raw) == 0 || string(raw) == "null" {
		return "", nil
	}
	return reqString(m, key)
}

func reqObject(m map[string]json.RawMessage, key string) (map[string]json.RawMessage, error) {
	raw, ok := m[key]
	if !ok {
		return nil, fmt.Errorf("config object %q is required", key)
	}
	var obj map[string]json.RawMessage
	if err := json.Unmarshal(raw, &obj); err != nil {
		return nil, fmt.Errorf("config object %q is required", key)
	}
	return obj, nil
}

func reqInt(m map[string]json.RawMessage, key string) (int, error) {
	raw, ok := m[key]
	if !ok || len(raw) == 0 || string(raw) == "null" {
		return 0, fmt.Errorf("config key %q is required", key)
	}
	var n int
	if err := json.Unmarshal(raw, &n); err != nil {
		return 0, fmt.Errorf("config key %q must be an integer", key)
	}
	return n, nil
}

// loadBase reads the shared root keys: host, sender, secret{api_key, hmac_secret}.
func loadBase(root map[string]json.RawMessage) (Config, error) {
	var cfg Config
	var err error
	if cfg.Host, err = reqString(root, "host"); err != nil {
		return cfg, err
	}
	if cfg.Sender, err = reqString(root, "sender"); err != nil {
		return cfg, err
	}
	secret, err := reqObject(root, "secret")
	if err != nil {
		return cfg, err
	}
	if cfg.APIKey, err = reqString(secret, "api_key"); err != nil {
		return cfg, err
	}
	if cfg.HMACSecret, err = reqString(secret, "hmac_secret"); err != nil {
		return cfg, err
	}
	return cfg, nil
}

// LoadMD reads root + md{port, target, symbol, depth}; optional "host" overrides root.
func LoadMD(path string) (Config, error) {
	root, err := parseRoot(path)
	if err != nil {
		return Config{}, err
	}
	cfg, err := loadBase(root)
	if err != nil {
		return cfg, err
	}
	md, err := reqObject(root, "md")
	if err != nil {
		return cfg, err
	}
	if h, err := optString(md, "host"); err != nil { // per-session host override
		return cfg, err
	} else if h != "" {
		cfg.Host = h
	}
	if cfg.Port, err = reqString(md, "port"); err != nil {
		return cfg, err
	}
	if cfg.Target, err = reqString(md, "target"); err != nil {
		return cfg, err
	}
	if cfg.Symbol, err = reqString(md, "symbol"); err != nil {
		return cfg, err
	}
	if cfg.Depth, err = reqInt(md, "depth"); err != nil {
		return cfg, err
	}
	return cfg, nil
}

// LoadOE reads root + oe{port, target}; optional "host" overrides root.
func LoadOE(path string) (Config, error) {
	root, err := parseRoot(path)
	if err != nil {
		return Config{}, err
	}
	cfg, err := loadBase(root)
	if err != nil {
		return cfg, err
	}
	oe, err := reqObject(root, "oe")
	if err != nil {
		return cfg, err
	}
	if h, err := optString(oe, "host"); err != nil { // per-session host override
		return cfg, err
	} else if h != "" {
		cfg.Host = h
	}
	if cfg.Port, err = reqString(oe, "port"); err != nil {
		return cfg, err
	}
	if cfg.Target, err = reqString(oe, "target"); err != nil {
		return cfg, err
	}
	return cfg, nil
}

// LoadDC reads root + dropcopy{port, target}; optional "host" overrides root.
func LoadDC(path string) (Config, error) {
	root, err := parseRoot(path)
	if err != nil {
		return Config{}, err
	}
	cfg, err := loadBase(root)
	if err != nil {
		return cfg, err
	}
	dc, err := reqObject(root, "dropcopy")
	if err != nil {
		return cfg, err
	}
	if h, err := optString(dc, "host"); err != nil { // per-session host override
		return cfg, err
	} else if h != "" {
		cfg.Host = h
	}
	if cfg.Port, err = reqString(dc, "port"); err != nil {
		return cfg, err
	}
	if cfg.Target, err = reqString(dc, "target"); err != nil {
		return cfg, err
	}
	return cfg, nil
}
