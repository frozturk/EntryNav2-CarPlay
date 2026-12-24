package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"reflect"
	"runtime"
	"strings"
	"testing"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/selfupdate"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit/fakeunit"
)

// testReleases has packages with a pretend carplayd, which the pretend unit can run.
type testReleases struct{ dir string }

var testTags = []api.Release{
	{Tag: "v0.4.3-beta.1", Name: "v0.4.3-beta.1", Channel: "beta", PublishedAt: "2026-12-24T08:22:28Z", Downloaded: true, Notes: "## Test\n\n- first\n- second"},
	{Tag: "v0.4.2", Name: "v0.4.2", Channel: "stable", PublishedAt: "2026-12-21T11:34:28Z", Latest: true, Downloaded: true, Notes: "## Stable\n\n- first"},
	{Tag: "v0.4.1", Name: "v0.4.1", Channel: "stable", PublishedAt: "2026-12-16T16:38:21Z", Downloaded: true},
}

func (s testReleases) List(context.Context) (api.ReleaseList, error) {
	return api.ReleaseList{Releases: testTags}, nil
}

func (s testReleases) Fetch(_ context.Context, tag string, _ api.Reporter) (string, error) {
	path := filepath.Join(s.dir, tag+".tar.gz")
	files, err := fakeunit.Package("../scripts/deploy", strings.TrimPrefix(tag, "v"))
	if err != nil {
		return "", err
	}
	return path, fakeunit.WriteArchive(path, files)
}

func testApp(t *testing.T) (*App, *fakeunit.Unit) {
	t.Helper()
	u, err := fakeunit.Start(fakeunit.Options{Root: t.TempDir(), Password: unit.DefaultPassword, OldServer: true})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(u.Close)
	dir := t.TempDir()
	a := &App{
		ctx: context.Background(), dataDir: dir, unit: unit.New(dir),
		releases: testReleases{t.TempDir()}, updater: selfupdate.New("0.0.0-dev"),
		emit: func(string, any) {},
	}
	t.Cleanup(a.unit.Close)
	return a, u
}

// The way of a normal user: connect, check, install, update, uninstall.
func TestInstallUpdateUninstall(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("fakeunit runs POSIX shell scripts")
	}
	a, u := testApp(t)
	req := api.ConnectRequest{Host: "127.0.0.1", Port: u.Port, Password: "wrong"}
	var e *api.Error
	if _, err := a.Connect(req); !errors.As(err, &e) || e.Code != api.ErrAuthFailed {
		t.Fatalf("wrong password: %v", err)
	}
	req.Password = a.DefaultPassword()
	if _, err := a.Connect(req); err != nil {
		t.Fatal(err)
	}
	if r, err := a.CheckCompat("v0.4.1"); err != nil || !r.Compatible {
		t.Fatalf("compat: %+v %v", r, err)
	}
	conf := filepath.Join(u.Root, "var/local/data/CarPlay/carplay.conf")
	for i, tag := range []string{"v0.4.1", "v0.4.2", "v0.4.3-beta.1", "v0.4.2"} {
		r, err := a.Install(tag)
		if err != nil || r.Version != strings.TrimPrefix(tag, "v") || !r.NeedsRestart {
			t.Fatalf("install %s: %+v %v", tag, r, err)
		}
		if i == 0 {
			if err := os.WriteFile(conf, []byte("wireless=1\n# mine\n"), 0o644); err != nil {
				t.Fatal(err)
			}
			continue
		}
		if b, _ := os.ReadFile(conf); string(b) != "wireless=1\n# mine\n" {
			t.Fatalf("settings changed by %s: %q", tag, b)
		}
	}
	if _, err := a.Uninstall(true); err != nil {
		t.Fatal(err)
	}
	if i, err := a.UnitInfo(); err != nil || i.InstalledVersion != "" {
		t.Fatalf("after uninstall: %+v %v", i, err)
	}
	if _, err := os.Stat(conf); err != nil {
		t.Fatal("settings were not kept")
	}
}

func TestOneOperationAtATime(t *testing.T) {
	a, _ := testApp(t)
	_, done, err := a.begin()
	if err != nil {
		t.Fatal(err)
	}
	var e *api.Error
	if err := a.Download("v0.4.2"); !errors.As(err, &e) || e.Code != api.ErrJobRunning {
		t.Fatalf("second operation: %v", err)
	}
	done()
	if err := a.Download("v0.4.2"); err != nil {
		t.Fatal(err)
	}
}

// TestDemo serves the real user interface and backend with a pretend unit, for looking at them in a
// browser: INSTALLER_DEMO=127.0.0.1:8099 go test -run TestDemo -timeout 0 .
func TestDemo(t *testing.T) {
	addr := os.Getenv("INSTALLER_DEMO")
	if addr == "" {
		t.Skip("INSTALLER_DEMO is not set")
	}
	a, u := testApp(t)
	events := make(chan string, 10000)
	a.emit = func(name string, data any) {
		b, _ := json.Marshal([]any{name, data})
		events <- string(b)
	}
	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.Dir("frontend/dist")))
	mux.HandleFunc("/call/{method}", func(w http.ResponseWriter, r *http.Request) {
		m := reflect.ValueOf(a).MethodByName(r.PathValue("method"))
		var raw []json.RawMessage
		if !m.IsValid() || json.NewDecoder(r.Body).Decode(&raw) != nil || len(raw) != m.Type().NumIn() {
			http.Error(w, "bad call", http.StatusBadRequest)
			return
		}
		in := make([]reflect.Value, len(raw))
		for i := range raw {
			v := reflect.New(m.Type().In(i))
			if err := json.Unmarshal(raw[i], v.Interface()); err != nil {
				http.Error(w, err.Error(), http.StatusBadRequest)
				return
			}
			in[i] = v.Elem()
		}
		var result any
		for _, v := range m.Call(in) {
			if err, ok := v.Interface().(error); ok {
				http.Error(w, err.Error(), http.StatusTeapot)
				return
			}
			if v.Kind() != reflect.Interface {
				result = v.Interface()
			}
		}
		_ = json.NewEncoder(w).Encode(result)
	})
	mux.HandleFunc("/events", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		for {
			w.(http.Flusher).Flush()
			select {
			case <-r.Context().Done():
				return
			case e := <-events:
				fmt.Fprintf(w, "data: %s\n\n", e)
			}
		}
	})
	fmt.Printf("http://%s  unit 127.0.0.1:%d  root %s\n", addr, u.Port, u.Root)
	t.Fatal(http.ListenAndServe(addr, mux))
}
