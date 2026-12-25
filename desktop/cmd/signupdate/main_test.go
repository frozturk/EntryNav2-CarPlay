package main

import (
	"bytes"
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/selfupdate"
)

func TestKeygenAndSign(t *testing.T) {
	dir := t.TempDir()
	keyFile := filepath.Join(dir, "seed") // a throw-away key
	noEnv := func(string) string { return "" }
	var out bytes.Buffer
	if err := run([]string{"keygen", "-out", keyFile}, noEnv, nil, &out, io.Discard); err != nil {
		t.Fatal(err)
	}
	if st, _ := os.Stat(keyFile); runtime.GOOS != "windows" && st.Mode().Perm() != 0o600 {
		t.Fatal(st.Mode())
	}
	seed, _ := os.ReadFile(keyFile)
	if strings.Contains(out.String(), strings.TrimSpace(string(seed))) {
		t.Fatal("private key printed")
	}
	if err := run([]string{"keygen", "-out", keyFile}, noEnv, nil, io.Discard, io.Discard); err == nil {
		t.Fatal("key file overwritten")
	}
	if again, _ := os.ReadFile(keyFile); !bytes.Equal(seed, again) {
		t.Fatal("key file changed")
	}
	b, err := base64.StdEncoding.DecodeString(strings.TrimSpace(out.String()))
	if err != nil {
		t.Fatal(err)
	}
	pub := ed25519.PublicKey(b)

	var files []string
	for _, p := range selfupdate.Platforms {
		f := filepath.Join(dir, selfupdate.FileName(p, "1.2.3-beta.1"))
		os.WriteFile(f, []byte(p), 0o600)
		files = append(files, p+"="+f)
	}
	manifest := filepath.Join(dir, "installer-update.json")
	env := func(n string) string {
		if n == "K" {
			return string(seed)
		}
		return ""
	}
	cmd := func(version string, files ...string) []string {
		return append([]string{"sign", "-version", version, "-key-env", "K", "-out", manifest}, files...)
	}
	if err := run(cmd("1.2.3-beta.1", files...), env, pub, io.Discard, io.Discard); err != nil {
		t.Fatal(err)
	}
	data, _ := os.ReadFile(manifest)
	sigText, _ := os.ReadFile(manifest + ".sig")
	sig, err := base64.StdEncoding.DecodeString(string(sigText))
	if err != nil || !ed25519.Verify(pub, data, sig) {
		t.Fatal("signature does not match", err)
	}
	var m selfupdate.Manifest
	if err := json.Unmarshal(data, &m); err != nil || m.Version != "1.2.3-beta.1" || len(m.Files) != 3 || m.Files["linux-amd64"].Size != 11 {
		t.Fatalf("%v %+v", err, m)
	}

	otherKey, _, _ := ed25519.GenerateKey(nil)
	for what, c := range map[string]struct {
		args []string
		env  func(string) string
		pub  ed25519.PublicKey
	}{
		"no key":          {cmd("1.2.3-beta.1", files...), noEnv, pub},
		"other app key":   {cmd("1.2.3-beta.1", files...), env, otherKey},
		"bad version":     {cmd("v1.2.3", files...), env, pub},
		"other version":   {cmd("1.2.4", files...), env, pub},
		"missing file":    {cmd("1.2.3-beta.1", files[:2]...), env, pub},
		"file twice":      {cmd("1.2.3-beta.1", files[0], files[0]), env, pub},
		"unknown name":    {cmd("1.2.3-beta.1", "plan9-386=x"), env, pub},
		"unknown command": {[]string{"x"}, env, pub},
		"no command":      {nil, env, pub},
	} {
		if err := run(c.args, c.env, c.pub, io.Discard, io.Discard); err == nil {
			t.Error("accepted:", what)
		} else if strings.Contains(err.Error(), strings.TrimSpace(string(seed))) {
			t.Error("key in the error:", what)
		}
	}
}
