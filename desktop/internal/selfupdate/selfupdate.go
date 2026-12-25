// Package selfupdate finds, verifies and installs new versions of this app.
package selfupdate

import (
	"context"
	"crypto/ed25519"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"sync"
	"time"

	"golang.org/x/mod/semver"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
)

const (
	tagPrefix  = "installer-"
	devVersion = "0.0.0-dev"
)

// Updater updates this app.
type Updater struct {
	current string // without a "v"
	key     ed25519.PublicKey
	gh      *gh.Client
	sys     system

	mu    sync.Mutex
	found *gh.Release // the update Check reported last
}

// system is what the updater needs from the computer. Tests replace it.
type system struct {
	goos, goarch string
	executable   func() (string, error)
	environ      func() []string
	run          func(ctx context.Context, name string, args ...string) error // waits for the end
	start        func(path string, env []string) error                        // does not wait
}

// New makes an updater for the running version. A version that is not X.Y.Z[-pre] and
// 0.0.0-dev never get an update.
func New(currentVersion string) *Updater {
	cache := ""
	if dir, err := os.UserCacheDir(); err == nil {
		cache = filepath.Join(dir, "EntryNav2CarPlayInstaller", "app-releases.json")
	}
	return newUpdater(currentVersion, PublicKey(), cache, nil, system{
		goos: runtime.GOOS, goarch: runtime.GOARCH,
		executable: os.Executable,
		environ:    os.Environ,
		run:        run,
		start:      start,
	})
}

func newUpdater(version string, key ed25519.PublicKey, cache string, t http.RoundTripper, sys system) *Updater {
	return &Updater{current: strings.TrimPrefix(version, "v"), key: key, gh: gh.New(cache, t), sys: sys}
}

func run(ctx context.Context, name string, args ...string) error {
	out, err := exec.CommandContext(ctx, name, args...).CombinedOutput()
	if err != nil {
		return api.E(api.ErrInternal, filepath.Base(name)+": "+err.Error()+": "+strings.TrimSpace(string(out)))
	}
	return nil
}

func start(path string, env []string) error {
	cmd := exec.Command(path)
	cmd.Dir = filepath.Dir(path)
	cmd.Env = env
	if err := cmd.Start(); err != nil {
		return err
	}
	return cmd.Process.Release()
}

func (u *Updater) platform() string {
	if u.sys.goos == "darwin" {
		return "darwin-universal"
	}
	return u.sys.goos + "-" + u.sys.goarch
}

// updatable tells if this build takes part in updates at all.
func (u *Updater) updatable() bool { return u.current != devVersion && gh.ValidVersion("v"+u.current) }

// Check looks for the newest version of this app.
func (u *Updater) Check(ctx context.Context, includePrerelease bool) (api.AppUpdate, error) {
	res := api.AppUpdate{Current: u.current}
	if !u.updatable() {
		return res, nil
	}
	all, err := u.gh.Releases(ctx)
	if err != nil {
		return res, err
	}
	var best *gh.Release
	newest := "v" + u.current
	for _, r := range all {
		v, ok := strings.CutPrefix(r.TagName, tagPrefix)
		if !ok || r.Draft || !gh.ValidVersion(v) || (isPre(r) && !includePrerelease) || semver.Compare(v, newest) <= 0 {
			continue
		}
		if _, ok := r.Asset(FileName(u.platform(), v[1:])); !ok {
			continue
		}
		best, newest = &r, v
	}
	u.mu.Lock()
	u.found = best
	u.mu.Unlock()
	if best != nil {
		res.Available = true
		res.Version = newest[1:]
		res.Prerelease = isPre(*best)
		res.Notes = best.Body
		res.URL = gh.ReleaseURL(best.TagName)
	}
	return res, nil
}

func isPre(r gh.Release) bool {
	return r.Prerelease || semver.Prerelease(strings.TrimPrefix(r.TagName, tagPrefix)) != ""
}

// Install installs the update Check found last and starts it. The caller then quits this app.
// After an error the running version is still in its place.
func (u *Updater) Install(ctx context.Context, r api.Reporter) (err error) {
	progress := func(state string, percent int) {
		if r.Progress != nil {
			r.Progress(api.Progress{Step: "appupdate", State: state, Percent: percent})
		}
	}
	logf := func(line string) {
		if r.Log != nil {
			r.Log(line)
		}
	}
	defer func() {
		if ctx.Err() != nil && err != nil {
			err = api.E(api.ErrCancelled, "")
		}
		if err != nil {
			progress("failed", -1)
		} else {
			progress("done", 100)
		}
	}()
	progress("running", -1)

	if len(u.key) != ed25519.PublicKeySize {
		return api.E(api.ErrSignature, "this build has no update key")
	}
	u.mu.Lock()
	rel := u.found
	u.mu.Unlock()
	if rel == nil || !u.updatable() {
		return api.E(api.ErrInvalidInput, "no update found")
	}
	target, err := u.locate()
	if err != nil {
		return err
	}
	// On the same volume as the app, so the last step is only a rename. This also shows
	// whether we may write there, before anything is downloaded.
	work, err := os.MkdirTemp(filepath.Dir(target), workPrefix)
	if err != nil {
		return api.E(api.ErrUpdateLocation, filepath.Dir(target))
	}
	defer os.RemoveAll(work)

	file, err := u.manifest(ctx, *rel)
	if err != nil {
		return err
	}
	logf("Downloading " + file.Name)
	tmp, err := u.gh.Save(ctx, rel.TagName, file.Name, file.Size, file.SHA256, work, func(p int) { progress("running", p) })
	if err != nil {
		return err
	}
	logf("Replacing " + target)
	switch u.sys.goos {
	case "darwin":
		return u.replaceMac(ctx, target, tmp, work)
	case "windows":
		return u.replaceWindows(ctx, target, tmp)
	default:
		return u.replaceLinux(ctx, target, tmp)
	}
}

// manifest downloads and verifies the signed manifest.
func (u *Updater) manifest(ctx context.Context, rel gh.Release) (File, error) {
	var parts [2][]byte
	for i, name := range []string{ManifestName, SignatureName} {
		a, ok := rel.Asset(name)
		if !ok {
			return File{}, api.E(api.ErrSignature, name+" is missing")
		}
		b, err := u.gh.Get(ctx, rel.TagName, a, 64<<10)
		if err != nil {
			return File{}, err
		}
		parts[i] = b
	}
	version := strings.TrimPrefix(rel.TagName, tagPrefix+"v")
	return verifyManifest(u.key, parts[0], parts[1], version, u.current, u.platform())
}

// CleanUp removes what an earlier update left behind. It returns at once: the old version may
// still be closing, so the work is done, and repeated, in the background.
func (u *Updater) CleanUp() {
	if !u.updatable() {
		return
	}
	go func() {
		for range 10 {
			time.Sleep(3 * time.Second)
			if u.cleanUp() {
				return
			}
		}
	}()
}

// cleanUp returns false if something could not be removed yet.
func (u *Updater) cleanUp() bool {
	target, err := u.locate()
	if err != nil {
		return true
	}
	dir, base := filepath.Split(target)
	files, err := os.ReadDir(dir)
	if err != nil {
		return true
	}
	clean := true
	for _, f := range files {
		left := slices.Contains(oldNames(base), f.Name())
		if strings.HasPrefix(f.Name(), workPrefix) {
			// Another window of this app may be updating right now.
			st, err := f.Info()
			left = err == nil && f.IsDir() && time.Since(st.ModTime()) > 24*time.Hour
		}
		if left && os.RemoveAll(filepath.Join(dir, f.Name())) != nil {
			clean = false
		}
	}
	return clean
}
