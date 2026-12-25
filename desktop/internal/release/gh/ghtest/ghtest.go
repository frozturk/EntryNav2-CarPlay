// Package ghtest is a fake GitHub for tests.
package ghtest

import (
	"context"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
)

const repoPath = "/oguzkarcan/EntryNav2-CarPlay"

// Server answers for every host name, over real TLS connections.
type Server struct {
	// Transport sends every connection to this server.
	Transport http.RoundTripper

	srv      *httptest.Server
	mu       sync.Mutex
	pageSize int
	releases []gh.Release
	files    map[string][]byte // tag/name
	hook     func(w http.ResponseWriter, r *http.Request) bool
	requests []string
}

// New starts a server that stops with the test.
func New(t testing.TB) *Server {
	s := &Server{pageSize: 100, files: map[string][]byte{}}
	s.srv = httptest.NewTLSServer(http.HandlerFunc(s.serve))
	t.Cleanup(s.srv.Close)
	addr := s.srv.Listener.Addr().String()
	s.Transport = &http.Transport{
		TLSClientConfig: &tls.Config{InsecureSkipVerify: true}, // test server only
		DialContext: func(ctx context.Context, network, _ string) (net.Conn, error) {
			return (&net.Dialer{}).DialContext(ctx, network, addr)
		},
	}
	return s
}

// Stop makes the network fail.
func (s *Server) Stop() {
	s.srv.CloseClientConnections()
	s.srv.Close()
}

// PageSize sets how many releases one page has.
func (s *Server) PageSize(n int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.pageSize = n
}

// Add adds a release with files. Digest and size are filled in like GitHub does.
func (s *Server) Add(r gh.Release, files map[string][]byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for name, b := range files {
		r.Assets = append(r.Assets, gh.Asset{Name: name, Size: int64(len(b)), Digest: "sha256:" + Sum(b), State: "uploaded"})
		s.files[r.TagName+"/"+name] = b
	}
	s.releases = append(s.releases, r)
}

// SetFile changes what is served, but not what the API says about it.
func (s *Server) SetFile(tag, name string, b []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.files[tag+"/"+name] = b
}

// Edit changes the release list.
func (s *Server) Edit(f func([]gh.Release) []gh.Release) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.releases = f(s.releases)
}

// Hook is asked first; it returns true if it answered.
func (s *Server) Hook(f func(w http.ResponseWriter, r *http.Request) bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.hook = f
}

// Requests returns host and path of all requests so far.
func (s *Server) Requests() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]string(nil), s.requests...)
}

// Sum is the SHA-256 in hex.
func Sum(b []byte) string {
	h := sha256.Sum256(b)
	return hex.EncodeToString(h[:])
}

func (s *Server) serve(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	s.requests = append(s.requests, r.Host+r.URL.Path)
	hook := s.hook
	s.mu.Unlock()
	if hook != nil && hook(w, r) {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	switch {
	case r.Host == "api.github.com" && r.URL.Path == "/repos"+repoPath+"/releases":
		s.list(w, r)
	case r.Host == "github.com" && strings.HasPrefix(r.URL.Path, repoPath+"/releases/download/"):
		http.Redirect(w, r, "https://release-assets.githubusercontent.com/"+
			strings.TrimPrefix(r.URL.Path, repoPath+"/releases/download/")+"?token=secret", http.StatusFound)
	case r.Host == "release-assets.githubusercontent.com":
		b, ok := s.files[strings.TrimPrefix(r.URL.Path, "/")]
		if !ok {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Length", fmt.Sprint(len(b)))
		_, _ = w.Write(b)
	default:
		http.NotFound(w, r)
	}
}

func (s *Server) list(w http.ResponseWriter, r *http.Request) {
	n := 1
	_, _ = fmt.Sscan(r.URL.Query().Get("page"), &n)
	from := min((n-1)*s.pageSize, len(s.releases))
	to := min(from+s.pageSize, len(s.releases))
	body, _ := json.Marshal(s.releases[from:to])
	etag := `W/"` + Sum(body) + `"`
	w.Header().Set("ETag", etag)
	if to < len(s.releases) {
		link := "https://api.github.com/repos" + repoPath + "/releases?per_page=100&page="
		w.Header().Set("Link", fmt.Sprintf(`<%s%d>; rel="next", <%s99>; rel="last"`, link, n+1, link))
	}
	if r.Header.Get("If-None-Match") == etag {
		w.WriteHeader(http.StatusNotModified)
		return
	}
	_, _ = w.Write(body)
}
