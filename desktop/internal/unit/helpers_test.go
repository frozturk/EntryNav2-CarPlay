//go:build !windows

package unit

import (
	"context"
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit/fakeunit"
)

const (
	deployDir = "../../../scripts/deploy"
	testPass  = "te$t'pa\"ss`x"

	dataPath   = "var/local/data/CarPlay/"
	pluginPath = "opt/hmi/data/ro/Plugins/EntryCarPlay/"
)

func startFake(t *testing.T, o fakeunit.Options) *fakeunit.Unit {
	t.Helper()
	if o.Password == "" {
		o.Password = testPass
	}
	if o.Root == "" {
		o.Root = t.TempDir()
	}
	u, err := fakeunit.Start(o)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(u.Close)
	return u
}

func testClient(t *testing.T) *Client {
	t.Helper()
	c := New(filepath.Join(t.TempDir(), "app"))
	c.pollEvery = 100 * time.Millisecond
	c.reconnectFor = 15 * time.Second
	t.Cleanup(c.Close)
	return c
}

func request(u *fakeunit.Unit) api.ConnectRequest {
	return api.ConnectRequest{Host: "127.0.0.1", Port: u.Port, Password: testPass}
}

// connect returns a pretend unit and a client that is connected to it.
func connect(t *testing.T) (*fakeunit.Unit, *Client) {
	t.Helper()
	u := startFake(t, fakeunit.Options{})
	c := testClient(t)
	if _, err := c.Connect(t.Context(), request(u)); err != nil {
		t.Fatal(err)
	}
	return u, c
}

func pack(t *testing.T, version string, change func(map[string][]byte)) string {
	t.Helper()
	files, err := fakeunit.Package(deployDir, version)
	if err != nil {
		t.Fatal(err)
	}
	if change != nil {
		change(files)
	}
	p := filepath.Join(t.TempDir(), version+".tar.gz")
	if err := fakeunit.WriteArchive(p, files); err != nil {
		t.Fatal(err)
	}
	return p
}

func code(err error) string {
	var e *api.Error
	if errors.As(err, &e) {
		return e.Code
	}
	if err != nil {
		return "other: " + err.Error()
	}
	return ""
}

func wantCode(t *testing.T, err error, want string) {
	t.Helper()
	if got := code(err); got != want {
		t.Fatalf("got %q (%v), want %q", got, err, want)
	}
}

func put(t *testing.T, u *fakeunit.Unit, name, text string) {
	t.Helper()
	p := filepath.Join(u.Root, name)
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(p, []byte(text), 0o600); err != nil {
		t.Fatal(err)
	}
}

func get(t *testing.T, u *fakeunit.Unit, name string) string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(u.Root, name))
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func has(u *fakeunit.Unit, name string) bool {
	_, err := os.Lstat(filepath.Join(u.Root, name))
	return err == nil
}

// snapshot returns mode and content of every file outside tmp and fake.
func snapshot(t *testing.T, u *fakeunit.Unit) map[string]string {
	t.Helper()
	m := map[string]string{}
	err := filepath.WalkDir(u.Root, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, _ := filepath.Rel(u.Root, p)
		if rel == "tmp" || rel == "fake" {
			return filepath.SkipDir
		}
		i, err := d.Info()
		if err != nil {
			return err
		}
		m[rel] = i.Mode().String()
		if i.Mode().IsRegular() {
			b, err := os.ReadFile(p)
			if err != nil {
				return err
			}
			m[rel] += " " + string(b)
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	return m
}

func sameSnapshot(t *testing.T, before, after map[string]string) {
	t.Helper()
	for k, v := range before {
		if after[k] != v {
			t.Errorf("%s changed:\n%q\n%q", k, v, after[k])
		}
	}
	for k := range after {
		if _, ok := before[k]; !ok {
			t.Errorf("%s is new", k)
		}
	}
}

// recorder collects progress and log lines.
type recorder struct {
	mu    sync.Mutex
	steps []string
	lines []string
	hook  func(api.Progress)
}

func (r *recorder) reporter() api.Reporter {
	return api.Reporter{
		Progress: func(p api.Progress) {
			r.mu.Lock()
			s := p.Step + ":" + p.State
			if len(r.steps) == 0 || r.steps[len(r.steps)-1] != s {
				r.steps = append(r.steps, s)
			}
			hook := r.hook
			r.mu.Unlock()
			if hook != nil {
				hook(p)
			}
		},
		Log: func(l string) {
			r.mu.Lock()
			r.lines = append(r.lines, l)
			r.mu.Unlock()
		},
	}
}

func (r *recorder) log() string {
	r.mu.Lock()
	defer r.mu.Unlock()
	return strings.Join(r.lines, "\n")
}

func (r *recorder) path() string {
	r.mu.Lock()
	defer r.mu.Unlock()
	return strings.Join(r.steps, " ")
}

func install(t *testing.T, c *Client, version string) api.InstallResult {
	t.Helper()
	res, err := c.Install(t.Context(), pack(t, version, nil), "v"+version, api.Reporter{})
	if err != nil {
		t.Fatal(err)
	}
	return res
}

func background() context.Context { return context.Background() }
