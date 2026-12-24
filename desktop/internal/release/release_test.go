package release

import (
	"bytes"
	"context"
	"errors"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh/ghtest"
)

var ctx = context.Background()

func add(s *ghtest.Server, tag string, pre bool, archive string) {
	name := archiveName(tag)
	s.Add(gh.Release{TagName: tag, Name: tag, Prerelease: pre, Body: "notes"}, map[string][]byte{
		name:     []byte(archive),
		sumsName: []byte(ghtest.Sum([]byte("other")) + "  entrynav2-carplay.tar\n" + ghtest.Sum([]byte(archive)) + "  " + name + "\n"),
	})
}

func code(t *testing.T, err error, want string) {
	t.Helper()
	var e *api.Error
	if !errors.As(err, &e) || e.Code != want {
		t.Fatalf("got error %v, want code %s", err, want)
	}
}

func mustList(t *testing.T, s *Store) api.ReleaseList {
	t.Helper()
	l, err := s.List(ctx)
	if err != nil {
		t.Fatal(err)
	}
	return l
}

// expire makes the next call ask GitHub again. It also starts a new Store, like a new app start.
func expire(t *testing.T, dir string, srv *ghtest.Server) *Store {
	t.Helper()
	p := filepath.Join(dir, "releases.json")
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	i := bytes.Index(b, []byte(`"fetchedAt":"`)) + len(`"fetchedAt":"`)
	copy(b[i:], "2001")
	if err := os.WriteFile(p, b, 0o600); err != nil {
		t.Fatal(err)
	}
	return newStore(dir, srv.Transport)
}

func TestListFiltersSortsAndMarks(t *testing.T) {
	srv := ghtest.New(t)
	srv.PageSize(2)
	add(srv, "v0.4.2", false, "a")
	add(srv, "v0.4.3-beta.1", true, "b")
	add(srv, "v0.2.8", true, "c")         // marked as pre-release, no suffix
	add(srv, "v0.1.0-beta.2", false, "d") // wrongly marked as a normal release
	add(srv, "v0.2.10", false, "e")
	add(srv, "v0.2.9", false, "f")
	add(srv, "v0.5.0-rc.1", true, "g")
	add(srv, "installer-v1.0.0", false, "h")
	add(srv, "speaker-test-1", true, "i")
	srv.Add(gh.Release{TagName: "v0.1.0-alpha.1"}, map[string][]byte{"carplay-visit.tar.gz": []byte("x")})
	srv.Add(gh.Release{TagName: "v9.0.0", Draft: true}, map[string][]byte{archiveName("v9.0.0"): []byte("x"), sumsName: []byte("x")})
	srv.Add(gh.Release{TagName: "v9.0.1"}, map[string][]byte{archiveName("v9.0.1"): []byte("x")})

	l := mustList(t, newStore(t.TempDir(), srv.Transport))
	var got []string
	for _, r := range l.Releases {
		s := r.Tag + " " + r.Channel
		if r.Latest {
			s += " latest"
		}
		got = append(got, s)
	}
	want := "v0.5.0-rc.1 prerelease,v0.4.3-beta.1 beta,v0.4.2 stable latest,v0.2.10 stable,v0.2.9 stable,v0.2.8 prerelease,v0.1.0-beta.2 beta"
	if s := strings.Join(got, ","); s != want {
		t.Fatalf("got  %s\nwant %s", s, want)
	}
	if n := len(srv.Requests()); n != 6 {
		t.Fatalf("%d requests for 12 releases in pages of 2", n)
	}
	if r := l.Releases[2]; l.Offline || r.Notes != "notes" || r.Size != 1 || r.Downloaded || r.URL != gh.RepoURL+"/releases/tag/v0.4.2" {
		t.Fatalf("%+v", r)
	}
}

func TestListUsesETagAndFreshCache(t *testing.T) {
	srv := ghtest.New(t)
	add(srv, "v1.0.0", false, "a")
	dir := t.TempDir()
	mustList(t, newStore(dir, srv.Transport))
	mustList(t, newStore(dir, srv.Transport))
	if n := len(srv.Requests()); n != 1 {
		t.Fatalf("a list younger than a minute was asked again: %d requests", n)
	}
	var tag string
	srv.Hook(func(_ http.ResponseWriter, r *http.Request) bool { tag = r.Header.Get("If-None-Match"); return false })
	if l := mustList(t, expire(t, dir, srv)); tag == "" || len(l.Releases) != 1 || l.Offline {
		t.Fatalf("etag %q list %+v", tag, l)
	}
	add(srv, "v1.1.0", false, "b")
	if l := mustList(t, expire(t, dir, srv)); len(l.Releases) != 2 {
		t.Fatalf("%+v", l)
	}
}

func TestListOfflineAndRateLimited(t *testing.T) {
	srv := ghtest.New(t)
	add(srv, "v1.0.0", false, "a")
	dir := t.TempDir()
	mustList(t, newStore(dir, srv.Transport))

	srv.Hook(func(w http.ResponseWriter, _ *http.Request) bool {
		w.Header().Set("X-RateLimit-Remaining", "0")
		w.WriteHeader(http.StatusForbidden)
		return true
	})
	if l := mustList(t, expire(t, dir, srv)); !l.Offline || len(l.Releases) != 1 {
		t.Fatalf("%+v", l)
	}
	_, err := newStore(t.TempDir(), srv.Transport).List(ctx)
	code(t, err, api.ErrRateLimited)

	srv.Stop()
	if l := mustList(t, expire(t, dir, srv)); !l.Offline || len(l.Releases) != 1 {
		t.Fatalf("%+v", l)
	}
	_, err = newStore(t.TempDir(), srv.Transport).List(ctx)
	code(t, err, api.ErrOffline)

	// A damaged cache must not break the app.
	os.WriteFile(filepath.Join(dir, "releases.json"), []byte("{"), 0o600)
	_, err = newStore(dir, srv.Transport).List(ctx)
	code(t, err, api.ErrOffline)

	c, cancel := context.WithCancel(ctx)
	cancel()
	_, err = newStore(t.TempDir(), srv.Transport).List(c)
	code(t, err, api.ErrCancelled)
}

func TestFailingLaterPageKeepsOldList(t *testing.T) {
	srv := ghtest.New(t)
	srv.PageSize(1)
	add(srv, "v1.0.0", false, "a")
	add(srv, "v1.1.0", false, "b")
	dir := t.TempDir()
	mustList(t, newStore(dir, srv.Transport))
	srv.Hook(func(w http.ResponseWriter, r *http.Request) bool {
		if r.URL.Query().Get("page") == "2" {
			w.WriteHeader(502)
			return true
		}
		return false
	})
	if l := mustList(t, expire(t, dir, srv)); !l.Offline || len(l.Releases) != 2 {
		t.Fatalf("%+v", l)
	}
}

func TestListDoesNotFollowForeignPages(t *testing.T) {
	srv := ghtest.New(t)
	srv.Hook(func(w http.ResponseWriter, r *http.Request) bool {
		w.Header().Set("Link", `<https://evil.example/releases>; rel="next"`)
		w.Write([]byte("[]"))
		return true
	})
	_, err := newStore(t.TempDir(), srv.Transport).List(ctx)
	code(t, err, api.ErrInternal)
	if n := len(srv.Requests()); n != 1 {
		t.Fatal(srv.Requests())
	}
}

func TestFetchDownloadsOnceAndWorksOffline(t *testing.T) {
	srv := ghtest.New(t)
	body := strings.Repeat("x", 300_000)
	add(srv, "v1.0.0", false, body)
	dir := filepath.Join(t.TempDir(), "sub")
	s := newStore(dir, srv.Transport)
	var steps []api.Progress
	p, err := s.Fetch(ctx, "v1.0.0", api.Reporter{Progress: func(p api.Progress) { steps = append(steps, p) }})
	if err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(p); string(b) != body || filepath.Base(p) != archiveName("v1.0.0") {
		t.Fatal("wrong file", p)
	}
	if last := steps[len(steps)-1]; len(steps) < 3 || last != (api.Progress{Step: "download", State: "done", Percent: 100}) {
		t.Fatalf("%+v", steps)
	}
	if !mustList(t, s).Releases[0].Downloaded {
		t.Fatal("not marked as downloaded")
	}
	n := len(srv.Requests())
	if _, err := s.Fetch(ctx, "v1.0.0", api.Reporter{}); err != nil || len(srv.Requests()) != n {
		t.Fatal("downloaded twice", err)
	}

	s = expire(t, dir, srv)
	srv.Stop()
	if _, err := s.Fetch(ctx, "v1.0.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	// Also without the list.
	os.Remove(filepath.Join(dir, "releases.json"))
	s = newStore(dir, srv.Transport)
	if _, err := s.Fetch(ctx, "v1.0.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	// A changed file must not be used.
	os.WriteFile(p, []byte("bad"), 0o600)
	_, err = s.Fetch(ctx, "v1.0.0", api.Reporter{})
	code(t, err, api.ErrOffline)
}

func TestFetchRepairsDamagedAndReplacedFiles(t *testing.T) {
	srv := ghtest.New(t)
	add(srv, "v1.0.0", false, "good")
	dir := t.TempDir()
	s := newStore(dir, srv.Transport)
	p, err := s.Fetch(ctx, "v1.0.0", api.Reporter{})
	if err != nil {
		t.Fatal(err)
	}
	os.WriteFile(p, []byte("bad!"), 0o600)
	if mustList(t, s).Releases[0].Downloaded {
		t.Fatal("damaged file counts as downloaded")
	}
	if _, err := s.Fetch(ctx, "v1.0.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(p); string(b) != "good" {
		t.Fatalf("%q", b)
	}
	srv.Edit(func([]gh.Release) []gh.Release { return nil })
	add(srv, "v1.0.0", false, "newer build")
	if _, err := expire(t, dir, srv).Fetch(ctx, "v1.0.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(p); string(b) != "newer build" {
		t.Fatalf("%q", b)
	}
}

func TestFetchWorksWhileAPIIsRateLimited(t *testing.T) {
	srv := ghtest.New(t)
	add(srv, "v1.0.0", false, "good")
	dir := t.TempDir()
	mustList(t, newStore(dir, srv.Transport))
	srv.Hook(func(w http.ResponseWriter, r *http.Request) bool {
		if r.Host == "api.github.com" {
			w.WriteHeader(429)
		}
		return r.Host == "api.github.com"
	})
	if _, err := expire(t, dir, srv).Fetch(ctx, "v1.0.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
}

func TestFetchRefusesBadDownloads(t *testing.T) {
	const tag = "v1.0.0"
	name := archiveName(tag)
	good := []byte("good archive")
	cases := map[string]struct {
		change func(*ghtest.Server)
		want   string
	}{
		"archive changed, same size": {func(s *ghtest.Server) { s.SetFile(tag, name, []byte("evil archive")) }, api.ErrChecksum},
		"archive longer":             {func(s *ghtest.Server) { s.SetFile(tag, name, append(good, '!')) }, api.ErrChecksum},
		"sums changed":               {func(s *ghtest.Server) { s.SetFile(tag, sumsName, []byte("x")) }, api.ErrChecksum},
		"digest and sums disagree": {func(s *ghtest.Server) {
			s.Edit(func(r []gh.Release) []gh.Release {
				for i, a := range r[0].Assets {
					if a.Name == name {
						r[0].Assets[i].Digest = "sha256:" + ghtest.Sum([]byte("evil archive"))
					}
				}
				return r
			})
			s.SetFile(tag, name, []byte("evil archive"))
		}, api.ErrChecksum},
		"no digest": {func(s *ghtest.Server) {
			s.Edit(func(r []gh.Release) []gh.Release {
				for i := range r[0].Assets {
					r[0].Assets[i].Digest = ""
				}
				return r
			})
		}, api.ErrChecksum},
		"too large": {func(s *ghtest.Server) {
			s.Edit(func(r []gh.Release) []gh.Release {
				for i := range r[0].Assets {
					r[0].Assets[i].Size = maxArchive + 1
				}
				return r
			})
		}, api.ErrChecksum},
		"redirect to a foreign host": {func(s *ghtest.Server) {
			s.Hook(func(w http.ResponseWriter, r *http.Request) bool {
				if r.Host == "github.com" && strings.HasSuffix(r.URL.Path, ".gz") {
					http.Redirect(w, r, "https://githubusercontent.com.evil.example/x", 302)
					return true
				}
				return false
			})
		}, api.ErrInternal},
		"redirect to http": {func(s *ghtest.Server) {
			s.Hook(func(w http.ResponseWriter, r *http.Request) bool {
				if r.Host == "github.com" {
					http.Redirect(w, r, "http://objects.githubusercontent.com/x", 302)
				}
				return r.Host == "github.com"
			})
		}, api.ErrInternal},
		"cut off": {func(s *ghtest.Server) {
			s.Hook(func(w http.ResponseWriter, r *http.Request) bool {
				if r.Host == "github.com" || !strings.HasSuffix(r.URL.Path, ".gz") {
					return false
				}
				w.Header().Set("Content-Length", "12")
				w.Write(good[:5])
				w.(http.Flusher).Flush()
				panic(http.ErrAbortHandler)
			})
		}, api.ErrOffline},
		"short without a length": {func(s *ghtest.Server) {
			s.Hook(func(w http.ResponseWriter, r *http.Request) bool {
				if r.Host == "github.com" || !strings.HasSuffix(r.URL.Path, ".gz") {
					return false
				}
				w.Write(good[:5])
				w.(http.Flusher).Flush()
				return true
			})
		}, api.ErrChecksum},
	}
	for what, c := range cases {
		t.Run(what, func(t *testing.T) {
			srv := ghtest.New(t)
			add(srv, tag, false, string(good))
			c.change(srv)
			dir := t.TempDir()
			var last api.Progress
			_, err := newStore(dir, srv.Transport).Fetch(ctx, tag, api.Reporter{Progress: func(p api.Progress) { last = p }})
			code(t, err, c.want)
			if last.State != "failed" {
				t.Errorf("%+v", last)
			}
			if strings.HasPrefix(what, "redirect") && !strings.Contains(err.Error(), "blocked address") {
				t.Error("the request was sent:", err)
			}
			if strings.Contains(err.Error(), "secret") {
				t.Error("download token in the error:", err)
			}
			for _, r := range srv.Requests() {
				if strings.Contains(r, "evil") {
					t.Error("asked", r)
				}
			}
			files, _ := os.ReadDir(dir)
			for _, f := range files {
				if f.Name() != "releases.json" {
					t.Error("left behind:", f.Name())
				}
			}
		})
	}
}

func TestFetchBadTags(t *testing.T) {
	srv := ghtest.New(t)
	s := newStore(t.TempDir(), srv.Transport)
	for _, tag := range []string{"", "v1", "v1.0", "1.0.0", "v1.0.0+x", "v1.0.0/..", "../v1.0.0", "v1.0.0-..", "v1.0.0-a/../b",
		"v1.0.0-a\\b", "v1.0.0\n", "v01.0.0", "v1.0.0-" + strings.Repeat("a", 80), "installer-v1.0.0"} {
		_, err := s.Fetch(ctx, tag, api.Reporter{})
		code(t, err, api.ErrInvalidInput)
	}
	if len(srv.Requests()) != 0 {
		t.Fatal(srv.Requests())
	}
	_, err := s.Fetch(ctx, "v1.0.0", api.Reporter{})
	code(t, err, api.ErrInvalidInput)
}

func TestFetchCancel(t *testing.T) {
	srv := ghtest.New(t)
	add(srv, "v1.0.0", false, "good")
	c, cancel := context.WithCancel(ctx)
	srv.Hook(func(w http.ResponseWriter, r *http.Request) bool {
		if strings.HasSuffix(r.URL.Path, ".gz") {
			cancel()
			<-r.Context().Done()
		}
		return false
	})
	_, err := newStore(t.TempDir(), srv.Transport).Fetch(c, "v1.0.0", api.Reporter{})
	code(t, err, api.ErrCancelled)
}

func TestFindSum(t *testing.T) {
	a, b := ghtest.Sum([]byte("a")), ghtest.Sum([]byte("b"))
	for in, want := range map[string]string{
		a + "  f\n":               a,
		a + " *f\r\n":             a,
		strings.ToUpper(a) + " f": a,
		a + "  g\n" + b + "  ./f": b,
		a + "  f\n" + b + "  f\n": "",
		a + "  f.x\n":             "",
		"1234  f\n":               "",
		"":                        "",
		a + "  f\n" + a + "  f\n": a,
		"# " + a + "  f\n":        "",
		a[:63] + "g" + "  f\n":    "",
		a + "  dir/f\n":           "",
	} {
		if got, ok := findSum(in, "f"); got != want || ok != (want != "") {
			t.Errorf("%q: %q %v", in, got, ok)
		}
	}
}

// TestRealGitHub reads the real project. Run it by hand with INSTALLER_TEST_NETWORK=1.
func TestRealGitHub(t *testing.T) {
	if os.Getenv("INSTALLER_TEST_NETWORK") == "" {
		t.Skip("INSTALLER_TEST_NETWORK is not set")
	}
	c, cancel := context.WithTimeout(ctx, 50*time.Second)
	defer cancel()
	s := New(t.TempDir())
	l, err := s.List(c)
	if err != nil {
		t.Fatal(err)
	}
	for _, r := range l.Releases {
		t.Log(r.Tag, r.Channel, r.Latest, r.Size)
	}
	p, err := s.Fetch(c, l.Releases[0].Tag, api.Reporter{Log: func(s string) { t.Log(s) }})
	t.Log(p, err)
	if err != nil {
		t.Fatal(err)
	}
}
