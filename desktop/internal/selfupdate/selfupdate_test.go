package selfupdate

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"errors"
	"io/fs"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh/ghtest"
)

var (
	ctx            = context.Background()
	pub, priv, _   = ed25519.GenerateKey(nil)
	_, otherKey, _ = ed25519.GenerateKey(nil)
)

func code(t *testing.T, err error, want string) {
	t.Helper()
	var e *api.Error
	if !errors.As(err, &e) || e.Code != want {
		t.Fatalf("got error %v, want code %s", err, want)
	}
}

// addApp publishes an app release where every platform gets the same file content.
func addApp(s *ghtest.Server, version string, pre bool, body []byte, key ed25519.PrivateKey, change func(*Manifest)) {
	m := Manifest{Version: version, Files: map[string]File{}}
	files := map[string][]byte{}
	for _, p := range Platforms {
		n := FileName(p, version)
		files[n] = body
		m.Files[p] = File{Name: n, SHA256: ghtest.Sum(body), Size: int64(len(body))}
	}
	if change != nil {
		change(&m)
	}
	data, _ := json.Marshal(m)
	files[ManifestName] = data
	files[SignatureName] = []byte(base64.StdEncoding.EncodeToString(ed25519.Sign(key, data)) + "\n")
	s.Add(gh.Release{TagName: "installer-v" + version, Prerelease: pre, Body: "notes " + version}, files)
}

// fake is a computer where an old version is installed.
type fake struct {
	system
	target   string
	env      []string
	started  []string
	startErr error
}

func newFake(t *testing.T, goos string) *fake {
	t.Helper()
	dir, err := filepath.EvalSymlinks(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	f := &fake{env: []string{"HOME=/home/me"}}
	exe := ""
	switch goos {
	case "windows":
		f.target = filepath.Join(dir, "Installer.exe")
		exe = f.target
	case "linux":
		f.target = filepath.Join(dir, "Installer.AppImage")
		mount := filepath.Join(dir, "mount")
		os.MkdirAll(filepath.Join(mount, "usr", "bin"), 0o755)
		exe = filepath.Join(mount, "usr", "bin", "app")
		os.WriteFile(exe, nil, 0o755)
		f.env = append(f.env, "APPIMAGE="+f.target, "APPDIR="+mount)
	}
	if err := os.WriteFile(f.target, []byte("old"), 0o755); err != nil {
		t.Fatal(err)
	}
	f.system = system{
		goos: goos, goarch: "amd64",
		executable: func() (string, error) { return exe, nil },
		environ:    func() []string { return f.env },
		run:        func(context.Context, string, ...string) error { t.Error("run called"); return nil },
		start: func(path string, env []string) error {
			b, _ := os.ReadFile(path)
			f.started = append(f.started, filepath.Base(path)+":"+string(b))
			f.env = env
			return f.startErr
		},
	}
	return f
}

func (f *fake) updater(t *testing.T, version string, srv *ghtest.Server) *Updater {
	return newUpdater(version, pub, filepath.Join(t.TempDir(), "c.json"), srv.Transport, f.system)
}

func (f *fake) files(t *testing.T) string {
	t.Helper()
	l, err := os.ReadDir(filepath.Dir(f.target))
	if err != nil {
		t.Fatal(err)
	}
	var n []string
	for _, e := range l {
		if e.Name() != "mount" {
			n = append(n, e.Name())
		}
	}
	return strings.Join(n, ",")
}

func TestCheck(t *testing.T) {
	srv := ghtest.New(t)
	srv.PageSize(2)
	srv.Add(gh.Release{TagName: "v9.9.9"}, map[string][]byte{"x": []byte("x")})
	addApp(srv, "1.1.0", false, []byte("a"), priv, nil)
	addApp(srv, "1.2.0", false, []byte("a"), priv, nil)
	addApp(srv, "1.3.0-beta.1", false, []byte("a"), priv, nil) // flag forgotten
	addApp(srv, "1.3.0-beta.2", true, []byte("a"), priv, nil)
	srv.Add(gh.Release{TagName: "installer-v3.0.0"}, map[string][]byte{"half-uploaded": []byte("x")})
	srv.Add(gh.Release{TagName: "installer-v1"}, nil)
	f := newFake(t, "linux")
	for _, c := range []struct {
		current string
		pre     bool
		want    string
	}{
		{"1.0.0", false, "1.2.0"},
		{"v1.0.0", false, "1.2.0"},
		{"1.0.0", true, "1.3.0-beta.2"},
		{"1.2.0", false, ""},
		{"1.2.0-beta.1", false, "1.2.0"},
		{"1.3.0", true, ""},
		{"2.0.0", true, ""},
		{"0.0.0-dev", true, ""},
		{"garbage", true, ""},
	} {
		got, err := f.updater(t, c.current, srv).Check(ctx, c.pre)
		if err != nil || got.Version != c.want || got.Available != (c.want != "") {
			t.Errorf("%+v: %+v %v", c, got, err)
		}
		if c.want != "" && (got.Notes != "notes "+c.want || got.URL != gh.RepoURL+"/releases/tag/installer-v"+c.want ||
			got.Prerelease != strings.Contains(c.want, "-")) {
			t.Errorf("%+v", got)
		}
	}
	// Without a key Check works and Install does not.
	u := newUpdater("1.0.0", nil, "", srv.Transport, f.system)
	if got, err := u.Check(ctx, false); err != nil || !got.Available {
		t.Fatal(got, err)
	}
	code(t, u.Install(ctx, api.Reporter{}), api.ErrSignature)

	srv.Stop()
	_, err := f.updater(t, "1.0.0", srv).Check(ctx, false)
	code(t, err, api.ErrOffline)
}

func install(t *testing.T, u *Updater) error {
	t.Helper()
	if got, err := u.Check(ctx, true); err != nil || !got.Available {
		t.Fatal(got, err)
	}
	return u.Install(ctx, api.Reporter{})
}

func TestInstallReplacesAndCleansUp(t *testing.T) {
	for _, goos := range []string{"windows", "linux"} {
		t.Run(goos, func(t *testing.T) {
			if goos == "linux" && runtime.GOOS == "windows" {
				t.Skip("needs Unix paths")
			}
			srv := ghtest.New(t)
			addApp(srv, "1.1.0", false, []byte("new"), priv, nil)
			f := newFake(t, goos)
			u := f.updater(t, "1.0.0", srv)
			base := filepath.Base(f.target)
			os.WriteFile(f.target+oldSuffix, []byte("older"), 0o600) // from an earlier update
			var last api.Progress
			if got, err := u.Check(ctx, false); err != nil || !got.Available {
				t.Fatal(got, err)
			}
			if err := u.Install(ctx, api.Reporter{Progress: func(p api.Progress) { last = p }}); err != nil {
				t.Fatal(err)
			}
			if last != (api.Progress{Step: "appupdate", State: "done", Percent: 100}) {
				t.Fatalf("%+v", last)
			}
			if !reflect.DeepEqual(f.started, []string{base + ":new"}) {
				t.Fatal(f.started)
			}
			if b, _ := os.ReadFile(f.target + oldSuffix); string(b) != "old" {
				t.Fatalf("old version not kept until the next start: %q", b)
			}
			if st, _ := os.Stat(f.target); goos == "linux" && st.Mode().Perm() != 0o755 {
				t.Fatal(st.Mode())
			}
			if goos == "linux" && !reflect.DeepEqual(f.env, []string{"HOME=/home/me"}) {
				t.Fatal(f.env)
			}
			if s := f.files(t); s != base+","+base+oldSuffix {
				t.Fatal(s)
			}
			if goos == "linux" {
				f.env = append(f.env, "APPIMAGE="+f.target, "APPDIR="+filepath.Join(filepath.Dir(f.target), "mount"))
			}
			// A fresh work folder can belong to another window, an old one is a leftover.
			fresh, stale := filepath.Join(filepath.Dir(f.target), workPrefix+"1"), filepath.Join(filepath.Dir(f.target), workPrefix+"2")
			os.Mkdir(fresh, 0o700)
			os.Mkdir(stale, 0o700)
			past := time.Now().Add(-48 * time.Hour)
			os.Chtimes(stale, past, past)
			if !u.cleanUp() {
				t.Fatal("not clean")
			}
			if s := f.files(t); s != filepath.Base(fresh)+","+base {
				t.Fatal(s)
			}
		})
	}
}

func TestInstallRollsBackWhenStartFails(t *testing.T) {
	for _, goos := range []string{"windows", "linux"} {
		t.Run(goos, func(t *testing.T) {
			if goos == "linux" && runtime.GOOS == "windows" {
				t.Skip("needs Unix paths")
			}
			srv := ghtest.New(t)
			addApp(srv, "1.1.0", false, []byte("new"), priv, nil)
			f := newFake(t, goos)
			f.startErr = errors.New("cannot start")
			if err := install(t, f.updater(t, "1.0.0", srv)); err == nil || !strings.Contains(err.Error(), "cannot start") {
				t.Fatal(err)
			}
			if b, _ := os.ReadFile(f.target); string(b) != "old" || f.files(t) != filepath.Base(f.target) {
				t.Fatalf("%q %s", b, f.files(t))
			}
		})
	}
}

func TestSwapRollsBackWhenNewVersionIsMissing(t *testing.T) {
	target := filepath.Join(t.TempDir(), "app")
	os.WriteFile(target, []byte("old"), 0o600)
	err := swap(ctx, target, target+".missing", func() error { t.Error("started"); return nil })
	if b, _ := os.ReadFile(target); err == nil || string(b) != "old" {
		t.Fatalf("%v %q", err, b)
	}
}

func TestInstallRefuses(t *testing.T) {
	const v = "1.1.0"
	tag := "installer-v" + v
	good := []byte("new")
	name := FileName("windows-amd64", v)
	cases := map[string]struct {
		key    ed25519.PrivateKey
		change func(*Manifest)
		serve  func(*ghtest.Server)
		want   string
	}{
		"other key":              {key: otherKey, want: api.ErrSignature},
		"manifest of an old one": {change: func(m *Manifest) { m.Version = "1.0.5" }, want: api.ErrSignature},
		"no file for us":         {change: func(m *Manifest) { delete(m.Files, "windows-amd64") }, want: api.ErrSignature},
		"path in the name": {change: func(m *Manifest) {
			f := m.Files["windows-amd64"]
			f.Name = "../" + f.Name
			m.Files["windows-amd64"] = f
		}, want: api.ErrSignature},
		"huge file": {change: func(m *Manifest) {
			f := m.Files["windows-amd64"]
			f.Size = MaxFileSize + 1
			m.Files["windows-amd64"] = f
		}, want: api.ErrSignature},
		"manifest changed after signing": {serve: func(s *ghtest.Server) {
			m := Manifest{Version: v, Files: map[string]File{"windows-amd64": {Name: name, SHA256: ghtest.Sum([]byte("bad")), Size: 3}}}
			b, _ := json.Marshal(m)
			s.SetFile(tag, ManifestName, b)
			s.Edit(func(r []gh.Release) []gh.Release {
				for i, a := range r[0].Assets {
					if a.Name == ManifestName {
						r[0].Assets[i].Size = int64(len(b))
					}
				}
				return r
			})
		}, want: api.ErrSignature},
		"no signature": {serve: func(s *ghtest.Server) {
			s.Edit(func(r []gh.Release) []gh.Release {
				for i, a := range r[0].Assets {
					if a.Name == SignatureName {
						r[0].Assets[i].Name = "x"
					}
				}
				return r
			})
		}, want: api.ErrSignature},
		"file changed": {serve: func(s *ghtest.Server) { s.SetFile(tag, name, []byte("bad")) }, want: api.ErrChecksum},
		"file shorter": {serve: func(s *ghtest.Server) { s.SetFile(tag, name, []byte("ne")) }, want: api.ErrChecksum},
		"cut off": {serve: func(s *ghtest.Server) {
			s.Hook(func(w http.ResponseWriter, r *http.Request) bool {
				if r.Host == "github.com" || !strings.HasSuffix(r.URL.Path, ".exe") {
					return false
				}
				w.Header().Set("Content-Length", "3")
				w.Write(good[:1])
				w.(http.Flusher).Flush()
				panic(http.ErrAbortHandler)
			})
		}, want: api.ErrOffline},
		"foreign host": {serve: func(s *ghtest.Server) {
			s.Hook(func(w http.ResponseWriter, r *http.Request) bool {
				if r.Host == "github.com" {
					http.Redirect(w, r, "https://evil.example/x", 302)
				}
				return r.Host == "github.com"
			})
		}, want: api.ErrInternal},
	}
	for what, c := range cases {
		t.Run(what, func(t *testing.T) {
			srv := ghtest.New(t)
			if c.key == nil {
				c.key = priv
			}
			addApp(srv, v, false, good, c.key, c.change)
			if c.serve != nil {
				c.serve(srv)
			}
			f := newFake(t, "windows")
			code(t, install(t, f.updater(t, "1.0.0", srv)), c.want)
			if b, _ := os.ReadFile(f.target); string(b) != "old" || f.started != nil || f.files(t) != filepath.Base(f.target) {
				t.Fatalf("%q %v %s", b, f.started, f.files(t))
			}
		})
	}
}

func TestVerifyManifestRefusesDowngrade(t *testing.T) {
	data, _ := json.Marshal(Manifest{Version: "1.0.0", Files: map[string]File{
		"linux-amd64": {Name: FileName("linux-amd64", "1.0.0"), SHA256: ghtest.Sum(nil), Size: 1}}})
	sig := []byte(base64.StdEncoding.EncodeToString(ed25519.Sign(priv, data)))
	if _, err := verifyManifest(pub, data, sig, "1.0.0", "0.9.0", "linux-amd64"); err != nil {
		t.Fatal(err)
	}
	for _, current := range []string{"1.0.0", "1.0.1", "1.1.0-beta.1"} {
		_, err := verifyManifest(pub, data, sig, "1.0.0", current, "linux-amd64")
		code(t, err, api.ErrSignature)
	}
	_, err := verifyManifest(pub, data, sig, "1.2.0", "0.9.0", "linux-amd64")
	code(t, err, api.ErrSignature)
}

func TestInstallWithoutCheckOrCancelled(t *testing.T) {
	srv := ghtest.New(t)
	addApp(srv, "1.1.0", false, []byte("new"), priv, nil)
	f := newFake(t, "windows")
	u := f.updater(t, "1.0.0", srv)
	code(t, u.Install(ctx, api.Reporter{}), api.ErrInvalidInput)
	if _, err := u.Check(ctx, false); err != nil {
		t.Fatal(err)
	}
	c, cancel := context.WithCancel(ctx)
	srv.Hook(func(http.ResponseWriter, *http.Request) bool { cancel(); return false })
	code(t, u.Install(c, api.Reporter{}), api.ErrCancelled)
	if f.files(t) != filepath.Base(f.target) {
		t.Fatal(f.files(t))
	}
}

func TestInstallInReadOnlyFolder(t *testing.T) {
	if runtime.GOOS == "windows" || os.Getuid() == 0 {
		t.Skip("folder modes do not stop this user")
	}
	srv := ghtest.New(t)
	addApp(srv, "1.1.0", false, []byte("new"), priv, nil)
	f := newFake(t, "windows")
	dir := filepath.Dir(f.target)
	os.Chmod(dir, 0o500)
	t.Cleanup(func() { os.Chmod(dir, 0o700) })
	code(t, install(t, f.updater(t, "1.0.0", srv)), api.ErrUpdateLocation)
	for _, r := range srv.Requests() {
		if !strings.HasPrefix(r, "api.") {
			t.Error("downloaded before the location check:", r)
		}
	}
}

func TestLocate(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("needs Unix paths")
	}
	f := newFake(t, "linux")
	mount := filepath.Join(filepath.Dir(f.target), "mount")
	other := t.TempDir()
	for _, c := range []struct {
		goos, exe string
		env       []string
		want      string
	}{
		{"darwin", "/Applications/A b.app/Contents/MacOS/x", nil, "/Applications/A b.app"},
		{"darwin", "/private/var/folders/x/AppTranslocation/1/d/A.app/Contents/MacOS/x", nil, ""},
		{"darwin", "/usr/local/bin/x", nil, ""},
		{"linux", mount + "/usr/bin/app", []string{"APPIMAGE=" + f.target, "APPDIR=" + mount}, f.target},
		{"linux", mount + "/usr/bin/app", []string{"APPDIR=" + mount}, ""},
		{"linux", mount + "/usr/bin/app", []string{"APPIMAGE=" + f.target}, ""},
		{"linux", mount + "/usr/bin/app", []string{"APPIMAGE=" + f.target, "APPDIR=" + other}, ""},
		{"linux", mount + "/usr/bin/app", []string{"APPIMAGE=" + other, "APPDIR=" + mount}, ""},
		{"linux", mount + "/usr/bin/app", []string{"APPIMAGE=" + f.target + "x", "APPDIR=" + mount}, ""},
		{"plan9", "/x", nil, ""},
	} {
		u := &Updater{sys: system{goos: c.goos, executable: func() (string, error) { return c.exe, nil }, environ: func() []string { return c.env }}}
		got, err := u.locate()
		if got != c.want {
			t.Errorf("%+v: %q %v", c, got, err)
		}
		if c.want == "" {
			code(t, err, api.ErrUpdateLocation)
		}
	}
}

func TestCleanEnv(t *testing.T) {
	got := cleanEnv([]string{"HOME=/h", "APPIMAGE=/a", "APPDIR=/tmp/.mount_x", "ARGV0=a", "OWD=/", "EMPTY=",
		"PATH=/tmp/.mount_x/usr/bin:/usr/bin:/tmp/.mount_xy/bin", "LD_LIBRARY_PATH=/tmp/.mount_x/usr/lib", "GTK=/tmp/.mount_x:"})
	want := []string{"HOME=/h", "EMPTY=", "PATH=/usr/bin:/tmp/.mount_xy/bin"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("%q", got)
	}
}

func TestParseKey(t *testing.T) {
	good := base64.StdEncoding.EncodeToString(pub)
	if !pub.Equal(parseKey("# note\n\n" + good + "\n")) {
		t.Fatal("good key refused")
	}
	for _, s := range []string{"", "# only a note\n", "abc", good[:40], good + good} {
		if parseKey(s) != nil {
			t.Errorf("accepted %q", s)
		}
	}
	if k := PublicKey(); k != nil && len(k) != ed25519.PublicKeySize {
		t.Fatal("bad key in pubkey.txt")
	}
}

type entry struct {
	name, body string
	mode       fs.FileMode
}

func makeZip(t *testing.T, entries []entry) string {
	t.Helper()
	var b bytes.Buffer
	z := zip.NewWriter(&b)
	for _, e := range entries {
		h := &zip.FileHeader{Name: e.name}
		h.SetMode(e.mode)
		w, err := z.CreateHeader(h)
		if err != nil {
			t.Fatal(err)
		}
		w.Write([]byte(e.body))
	}
	z.Close()
	p := filepath.Join(t.TempDir(), "a.zip")
	os.WriteFile(p, b.Bytes(), 0o600)
	return p
}

func TestUnzip(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("only used on macOS")
	}
	const app = bundleName + "/"
	link := fs.ModeSymlink | 0o777
	p, err := unzipApp(makeZip(t, []entry{
		{app + "V/A/f", "x", 0o755 | fs.ModeSetuid},
		{app + "V/Current", "A", link},
		{app + "f", "V/Current/f", link},
		{"__MACOSX/" + app + "._f", "x", 0o644},
		{app + "V/._A", "x", 0o644},
	}), filepath.Join(t.TempDir(), "new"))
	if err != nil {
		t.Fatal(err)
	}
	if b, err := os.ReadFile(p + "/f"); string(b) != "x" {
		t.Fatal(err)
	}
	if _, err := os.Lstat(p + "/V/._A"); err == nil {
		t.Fatal("attribute file unpacked")
	}
	if st, _ := os.Lstat(p + "/V/A/f"); st.Mode() != 0o755 {
		t.Fatal(st.Mode())
	}
	for what, e := range map[string][]entry{
		"parent":           {{app + "../../x", "x", 0o644}},
		"absolute":         {{"/x", "x", 0o644}},
		"beside the app":   {{app + "f", "x", 0o644}, {"other", "x", 0o644}},
		"backslash":        {{app + "a\\b", "x", 0o644}},
		"twice":            {{app + "f", "x", 0o644}, {app + "f", "y", 0o644}},
		"empty":            {},
		"absolute link":    {{app + "l", "/etc", link}},
		"link out":         {{app + "l", "../..", link}},
		"link to sibling":  {{app + "l", "../other", link}},
		"link out by link": {{app + "a/b/f", "x", 0o644}, {app + "a/b/s", "../..", link}, {app + "m", "a/b/s/..", link}},
		"broken link":      {{app + "l", "nothing", link}},
		"write by link":    {{app + "l", ".", link}, {app + "l/f", "x", 0o644}},
		"app is a link":    {{bundleName, ".", link}},
		"device":           {{app + "d", "", fs.ModeDevice | 0o644}},
	} {
		dir := t.TempDir()
		if _, err := unzipApp(makeZip(t, e), filepath.Join(dir, "new")); err == nil {
			t.Error("accepted:", what)
		}
		if l, _ := os.ReadDir(dir); len(l) > 1 {
			t.Error("escaped:", what)
		}
	}
}

// makeApp builds a small signed app. The program writes its version next to the bundle.
func makeApp(t *testing.T, dir, version string) string {
	t.Helper()
	app := filepath.Join(dir, bundleName)
	macos := filepath.Join(app, "Contents", "MacOS")
	os.MkdirAll(macos, 0o755)
	src := filepath.Join(t.TempDir(), "main.go")
	os.WriteFile(src, []byte(`package main
import ("os"; "path/filepath")
func main() {
	exe, _ := os.Executable()
	os.WriteFile(filepath.Join(exe, "../../../../started"), []byte("`+version+`"), 0o600)
}`), 0o600)
	os.WriteFile(filepath.Join(app, "Contents", "Info.plist"), []byte(`<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict><key>CFBundleExecutable</key><string>app</string>
<key>CFBundleIdentifier</key><string>test.entrynav2.selfupdate</string>
<key>CFBundlePackageType</key><string>APPL</string><key>LSUIElement</key><true/>
<key>CFBundleShortVersionString</key><string>`+version+`</string></dict></plist>`), 0o644)
	for _, c := range [][]string{
		{"go", "build", "-o", filepath.Join(macos, "app"), src},
		{"/usr/bin/codesign", "--force", "--deep", "-s", "-", app},
	} {
		if out, err := exec.Command(c[0], c[1:]...).CombinedOutput(); err != nil {
			t.Fatalf("%v: %v %s", c, err, out)
		}
	}
	return app
}

func bundleVersion(t *testing.T, app string) string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(app, "Contents", "Info.plist"))
	if err != nil {
		t.Fatal(err)
	}
	s := string(b)
	return s[strings.LastIndex(s, "<string>")+8 : strings.LastIndex(s, "</string>")]
}

// TestMacBundle replaces a real bundle with real codesign and ditto. With INSTALLER_TEST_OPEN=1
// it also starts the new version with the real "open -n".
func TestMacBundle(t *testing.T) {
	if runtime.GOOS != "darwin" {
		t.Skip("needs macOS")
	}
	newApp := makeApp(t, t.TempDir(), "1.1.0")
	pack := func(name string) []byte { // the same command as packaging/build_macos.sh
		p := filepath.Join(t.TempDir(), name)
		if out, err := exec.Command("/usr/bin/ditto", "-c", "-k", "--keepParent", newApp, p).CombinedOutput(); err != nil {
			t.Fatalf("%v %s", err, out)
		}
		b, _ := os.ReadFile(p)
		return b
	}
	good := pack("good.zip")
	// Changed after signing.
	os.WriteFile(filepath.Join(newApp, "Contents", "Info.plist"), []byte("<plist/>"), 0o644)
	broken := pack("broken.zip")

	for _, c := range []struct {
		name    string
		zip     []byte
		openErr error
		want    string
	}{
		{"good", good, nil, ""},
		{"open fails", good, api.E(api.ErrInternal, "open"), api.ErrInternal},
		{"broken seal", broken, nil, api.ErrSignature},
	} {
		t.Run(c.name, func(t *testing.T) {
			srv := ghtest.New(t)
			addApp(srv, "1.1.0", false, c.zip, priv, nil)
			dir, _ := filepath.EvalSymlinks(t.TempDir())
			app := makeApp(t, dir, "1.0.0")
			opened := false
			realOpen := os.Getenv("INSTALLER_TEST_OPEN") != "" && c.openErr == nil
			u := newUpdater("1.0.0", pub, "", srv.Transport, system{
				goos: "darwin", goarch: "arm64",
				executable: func() (string, error) { return filepath.Join(app, "Contents", "MacOS", "app"), nil },
				environ:    os.Environ,
				run: func(ctx context.Context, name string, args ...string) error {
					if name == "/usr/bin/open" {
						opened = true
						if !reflect.DeepEqual(args, []string{"-n", app}) {
							t.Error(args)
						}
						if !realOpen {
							return c.openErr
						}
					}
					return run(ctx, name, args...)
				},
			})
			err := install(t, u)
			if c.want != "" {
				code(t, err, c.want)
				if bundleVersion(t, app) != "1.0.0" || opened != (c.openErr != nil) {
					t.Fatal("old version is not back")
				}
			} else {
				if err != nil {
					t.Fatal(err)
				}
				if bundleVersion(t, app) != "1.1.0" || bundleVersion(t, app+oldSuffix) != "1.0.0" || !opened {
					t.Fatal("not replaced")
				}
				if realOpen {
					var b []byte
					for range 100 {
						if b, _ = os.ReadFile(filepath.Join(dir, "started")); len(b) > 0 {
							break
						}
						time.Sleep(100 * time.Millisecond)
					}
					if string(b) != "1.1.0" {
						t.Fatalf("new version did not start: %q", b)
					}
					os.Remove(filepath.Join(dir, "started"))
				}
				if !u.cleanUp() {
					t.Fatal("not clean")
				}
			}
			if out, err := exec.Command("/usr/bin/codesign", "--verify", "--deep", "--strict", app).CombinedOutput(); err != nil {
				t.Fatalf("%v %s", err, out)
			}
			if l, _ := os.ReadDir(dir); len(l) != 1 {
				t.Fatal(l)
			}
		})
	}
}

// TestMacDiskImage runs the check on a real mounted, read-only disk image.
func TestMacDiskImage(t *testing.T) {
	if runtime.GOOS != "darwin" {
		t.Skip("needs macOS")
	}
	src, dir := t.TempDir(), t.TempDir()
	makeApp(t, src, "1.0.0")
	dmg, mount := filepath.Join(dir, "a.dmg"), filepath.Join(dir, "mount")
	hdiutil := func(args ...string) {
		t.Helper()
		if out, err := exec.Command("/usr/bin/hdiutil", args...).CombinedOutput(); err != nil {
			t.Fatalf("hdiutil %v: %v %s", args, err, out)
		}
	}
	hdiutil("create", "-quiet", "-srcfolder", src, "-format", "UDZO", dmg)
	hdiutil("attach", "-quiet", "-nobrowse", "-readonly", "-mountpoint", mount, dmg)
	t.Cleanup(func() { hdiutil("detach", "-quiet", "-force", mount) })

	srv := ghtest.New(t)
	addApp(srv, "1.1.0", false, []byte("new"), priv, nil)
	u := newUpdater("1.0.0", pub, "", srv.Transport, system{goos: "darwin", environ: os.Environ,
		executable: func() (string, error) { return filepath.Join(mount, bundleName, "Contents", "MacOS", "app"), nil }})
	code(t, install(t, u), api.ErrUpdateLocation)
}

// TestMain lets this test program play the installed app: copied to a file named Installer.* it
// waits like the running old version, or notes that the new version was started.
func TestMain(m *testing.M) {
	exe, _ := os.Executable()
	if !strings.HasPrefix(filepath.Base(exe), "Installer.") {
		os.Exit(m.Run())
	}
	if os.Getenv("PLAY_OLD_VERSION") != "" {
		time.Sleep(time.Minute)
		return
	}
	os.WriteFile(filepath.Join(filepath.Dir(exe), "started"), []byte("new"+os.Getenv("APPDIR")), 0o600)
}

// TestReplaceRunningProgram replaces a program that is running and really starts the new one.
// On Windows this shows that a running exe can be renamed.
func TestReplaceRunningProgram(t *testing.T) {
	self, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	newProgram, err := os.ReadFile(self)
	if err != nil {
		t.Fatal(err)
	}
	newProgram = append(newProgram, "NEW"...) // systems ignore data after the program
	for _, goos := range []string{"windows", "linux"} {
		t.Run(goos, func(t *testing.T) {
			if (goos == "windows") != (runtime.GOOS == "windows") && runtime.GOOS != "darwin" {
				t.Skip("other system")
			}
			srv := ghtest.New(t)
			addApp(srv, "1.1.0", false, newProgram, priv, nil)
			f := newFake(t, goos)
			f.system.start = func(path string, env []string) error {
				if goos == "windows" {
					os.Chmod(path, 0o755) // for this test on a Mac; Windows has no such mode
				}
				return start(path, env)
			}
			if goos == "windows" {
				f.system.environ = os.Environ
			}
			os.Remove(f.target)
			if err := copyFile(self, f.target); err != nil {
				t.Fatal(err)
			}
			running := exec.Command(f.target)
			running.Env = append(os.Environ(), "PLAY_OLD_VERSION=1")
			if err := running.Start(); err != nil {
				t.Fatal(err)
			}
			stop := func() { running.Process.Kill(); running.Wait() }
			defer stop()
			u := f.updater(t, "1.0.0", srv)
			if err := install(t, u); err != nil {
				t.Fatal(err)
			}
			started := filepath.Join(filepath.Dir(f.target), "started")
			var b []byte
			for range 200 {
				if b, _ = os.ReadFile(started); len(b) > 0 {
					break
				}
				time.Sleep(50 * time.Millisecond)
			}
			if string(b) != "new" {
				t.Fatalf("new version did not start: %q", b)
			}
			if b, _ := os.ReadFile(f.target); !bytes.HasSuffix(b, []byte("NEW")) {
				t.Fatal("not replaced")
			}
			stop()
			time.Sleep(200 * time.Millisecond) // the new program closes
			if !u.cleanUp() {
				t.Fatal("not clean")
			}
			if s := f.files(t); s != filepath.Base(f.target)+",started" {
				t.Fatal(s)
			}
		})
	}
}
