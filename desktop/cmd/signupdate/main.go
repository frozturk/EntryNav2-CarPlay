// Command signupdate makes the signed manifest of an app release.
//
//	signupdate keygen -out <private seed file>
//	signupdate sign -version 1.2.3 -key-env INSTALLER_SIGN_KEY -out installer-update.json \
//	    darwin-universal=<file> windows-amd64=<file> linux-amd64=<file>
//
// The private key is the base64 text keygen writes. sign reads it from the environment only.
package main

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/selfupdate"
)

const usage = `usage:
  signupdate keygen -out <private seed file>
  signupdate sign -version X.Y.Z -key-env INSTALLER_SIGN_KEY -out installer-update.json darwin-universal=<file> windows-amd64=<file> linux-amd64=<file>`

func main() {
	if err := run(os.Args[1:], os.Getenv, selfupdate.PublicKey(), os.Stdout, os.Stderr); err != nil {
		fmt.Fprintln(os.Stderr, "signupdate:", err)
		os.Exit(1)
	}
}

func run(args []string, getenv func(string) string, embedded ed25519.PublicKey, stdout, stderr io.Writer) error {
	if len(args) == 0 {
		return errors.New(usage)
	}
	fl := flag.NewFlagSet(args[0], flag.ContinueOnError)
	fl.SetOutput(stderr)
	out := fl.String("out", "", "output file")
	switch args[0] {
	case "keygen":
		if err := fl.Parse(args[1:]); err != nil {
			return err
		}
		if *out == "" || fl.NArg() != 0 {
			return errors.New(usage)
		}
		return keygen(*out, stdout)
	case "sign":
		version := fl.String("version", "", "version without a v")
		keyEnv := fl.String("key-env", "INSTALLER_SIGN_KEY", "name of the environment variable with the private key")
		if err := fl.Parse(args[1:]); err != nil {
			return err
		}
		if *out == "" {
			return errors.New(usage)
		}
		return sign(*version, getenv(*keyEnv), *keyEnv, *out, fl.Args(), embedded, stderr)
	}
	return errors.New(usage)
}

func keygen(path string, stdout io.Writer) error {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return err
	}
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return err
	}
	_, err = fmt.Fprintln(f, base64.StdEncoding.EncodeToString(priv.Seed()))
	if err := errors.Join(err, f.Sync(), f.Close()); err != nil {
		return err
	}
	fmt.Fprintln(stdout, base64.StdEncoding.EncodeToString(pub))
	return nil
}

func sign(version, keyText, keyEnv, out string, files []string, embedded ed25519.PublicKey, stderr io.Writer) error {
	if !gh.ValidVersion("v" + version) {
		return fmt.Errorf("bad version %q, want X.Y.Z or X.Y.Z-beta.N", version)
	}
	// Do not print the text or the decode error: they could show the key.
	seed, err := base64.StdEncoding.DecodeString(strings.TrimSpace(keyText))
	if err != nil || len(seed) != ed25519.SeedSize {
		return fmt.Errorf("%s does not hold a private key", keyEnv)
	}
	key := ed25519.NewKeyFromSeed(seed)
	if len(embedded) == 0 {
		fmt.Fprintln(stderr, "warning: internal/selfupdate/pubkey.txt has no key, installed apps cannot check this signature")
	} else if !embedded.Equal(key.Public()) {
		return errors.New("the private key does not belong to internal/selfupdate/pubkey.txt")
	}

	m := selfupdate.Manifest{Version: version, Files: map[string]selfupdate.File{}}
	for _, arg := range files {
		platform, path, _ := strings.Cut(arg, "=")
		if !slices.Contains(selfupdate.Platforms, platform) || path == "" {
			return fmt.Errorf("bad argument %q", arg)
		}
		if _, ok := m.Files[platform]; ok {
			return fmt.Errorf("%s is given twice", platform)
		}
		if want := selfupdate.FileName(platform, version); filepath.Base(path) != want {
			return fmt.Errorf("%s must be named %s", path, want)
		}
		if m.Files[platform], err = describe(path); err != nil {
			return err
		}
	}
	for _, p := range selfupdate.Platforms {
		if _, ok := m.Files[p]; !ok {
			return fmt.Errorf("no file for %s", p)
		}
	}
	data, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return err
	}
	sig := base64.StdEncoding.EncodeToString(ed25519.Sign(key, data))
	if err := os.WriteFile(out, data, 0o644); err != nil {
		return err
	}
	return os.WriteFile(out+".sig", []byte(sig), 0o644)
}

func describe(path string) (selfupdate.File, error) {
	f, err := os.Open(path)
	if err != nil {
		return selfupdate.File{}, err
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, f)
	if err != nil {
		return selfupdate.File{}, err
	}
	if n == 0 || n > selfupdate.MaxFileSize {
		return selfupdate.File{}, fmt.Errorf("%s: unexpected size %d", path, n)
	}
	return selfupdate.File{Name: filepath.Base(path), SHA256: hex.EncodeToString(h.Sum(nil)), Size: n}, nil
}
