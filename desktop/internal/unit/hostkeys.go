package unit

import (
	"encoding/base64"
	"encoding/json"
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"sync"

	"golang.org/x/crypto/ssh"
)

// pin is one trusted host key.
type pin struct {
	Type string `json:"type"`
	Key  string `json:"key"` // base64
}

func pinOf(k ssh.PublicKey) pin {
	return pin{Type: k.Type(), Key: base64.StdEncoding.EncodeToString(k.Marshal())}
}

func (p pin) matches(k ssh.PublicKey) bool { return p == pinOf(k) }

// pinStore keeps the trusted host keys in a JSON file, by "host:port".
type pinStore struct {
	path string

	mu    sync.Mutex
	shown map[string]pin // refused keys, waiting for the user's decision
}

func (s *pinStore) load() (map[string]pin, error) {
	b, err := os.ReadFile(s.path)
	if errors.Is(err, fs.ErrNotExist) {
		return map[string]pin{}, nil
	}
	if err != nil {
		return nil, err
	}
	m := map[string]pin{}
	if err := json.Unmarshal(b, &m); err != nil {
		return nil, err
	}
	return m, nil
}

// get returns an empty pin for an unknown host. An unreadable file is an error, so that a damaged
// file does not silently remove the protection: the user has to accept the key again.
func (s *pinStore) get(name string) (pin, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	m, err := s.load()
	return m[name], err
}

func (s *pinStore) showed(name string, k ssh.PublicKey) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.shown == nil {
		s.shown = map[string]pin{}
	}
	s.shown[name] = pinOf(k)
}

func (s *pinStore) mayAccept(name string, k ssh.PublicKey) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	p, ok := s.shown[name]
	return !ok || p.matches(k)
}

func (s *pinStore) put(name string, k ssh.PublicKey) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.shown, name)
	m, err := s.load()
	if err != nil {
		m = map[string]pin{}
	}
	if err == nil && m[name].matches(k) {
		return nil
	}
	m[name] = pinOf(k)
	b, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return err
	}
	return writePrivate(s.path, b)
}

// writePrivate writes a file that only the user can read, completely or not at all.
func writePrivate(path string, b []byte) error {
	if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
		return err
	}
	f, err := os.CreateTemp(filepath.Dir(path), ".tmp-*") // mode 0600
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	_, err = f.Write(b)
	if err == nil {
		err = f.Sync()
	}
	if cerr := f.Close(); err == nil {
		err = cerr
	}
	if err != nil {
		return err
	}
	return os.Rename(f.Name(), path)
}
