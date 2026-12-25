package main

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"github.com/wailsapp/wails/v2/pkg/runtime"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/selfupdate"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit"
)

// App is bound to the frontend as window.go.main.App. Every method rejects with "code: detail".
type App struct {
	ctx      context.Context
	dataDir  string
	unit     *unit.Client
	releases releaseSource
	updater  *selfupdate.Updater
	emit     func(event string, data any)

	mu     sync.Mutex
	busy   bool
	cancel context.CancelFunc
}

// releaseSource is a *release.Store, except in tests.
type releaseSource interface {
	List(ctx context.Context) (api.ReleaseList, error)
	Fetch(ctx context.Context, tag string, r api.Reporter) (string, error)
}

// NewApp prepares the data folder and the backends.
func NewApp() (*App, error) {
	base, err := os.UserConfigDir()
	if err != nil {
		return nil, err
	}
	dir := filepath.Join(base, "EntryNav2CarPlayInstaller")
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return nil, err
	}
	a := &App{
		ctx:      context.Background(),
		dataDir:  dir,
		unit:     unit.New(dir),
		releases: release.New(filepath.Join(dir, "releases")),
		updater:  selfupdate.New(version),
	}
	a.emit = func(event string, data any) { runtime.EventsEmit(a.ctx, event, data) }
	return a, nil
}

func (a *App) startup(ctx context.Context) {
	a.ctx = ctx
	a.updater.CleanUp()
}

func (a *App) shutdown(context.Context) { a.unit.Close() }

func (a *App) reporter() api.Reporter {
	return api.Reporter{
		Progress: func(p api.Progress) { a.emit("progress", p) },
		Log:      func(line string) { a.emit("log", line) },
	}
}

// begin allows one long operation at a time and makes it cancellable.
func (a *App) begin() (context.Context, func(), error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.busy {
		return nil, nil, api.E(api.ErrJobRunning, "")
	}
	ctx, cancel := context.WithCancel(a.ctx)
	a.busy, a.cancel = true, cancel
	return ctx, func() {
		cancel()
		a.mu.Lock()
		a.busy, a.cancel = false, nil
		a.mu.Unlock()
	}, nil
}

// coded makes sure the frontend always gets a code it knows.
func coded(err error) error {
	if err == nil {
		return nil
	}
	var e *api.Error
	if errors.As(err, &e) {
		return e
	}
	if errors.Is(err, context.Canceled) {
		return api.E(api.ErrCancelled, "")
	}
	return api.E(api.ErrInternal, err.Error())
}

// Version returns the app version.
func (a *App) Version() string { return version }

// DefaultPassword returns the password most units use.
func (a *App) DefaultPassword() string { return unit.DefaultPassword }

// Cancel stops the running operation where that is safe.
func (a *App) Cancel() {
	a.mu.Lock()
	defer a.mu.Unlock()
	if a.cancel != nil {
		a.cancel()
	}
}

// Discover searches the ENET link for the head unit.
func (a *App) Discover() (api.Discovery, error) {
	d, err := unit.Discover(a.ctx)
	return d, coded(err)
}

// Connect opens the SSH connection.
func (a *App) Connect(req api.ConnectRequest) (api.UnitInfo, error) {
	i, err := a.unit.Connect(a.ctx, req)
	return i, coded(err)
}

// Disconnect closes the SSH connection.
func (a *App) Disconnect() { a.unit.Close() }

// UnitInfo reads the unit's state again.
func (a *App) UnitInfo() (api.UnitInfo, error) {
	i, err := a.unit.Info(a.ctx)
	return i, coded(err)
}

// Releases lists the installable CarPlay releases.
func (a *App) Releases() (api.ReleaseList, error) {
	l, err := a.releases.List(a.ctx)
	return l, coded(err)
}

// Download fetches and verifies a release so it can be installed without internet.
func (a *App) Download(tag string) error {
	ctx, done, err := a.begin()
	if err != nil {
		return coded(err)
	}
	defer done()
	_, err = a.releases.Fetch(ctx, tag, a.reporter())
	return coded(err)
}

// CheckCompat uploads the release to the unit's /tmp and runs its compatibility check.
func (a *App) CheckCompat(tag string) (api.CompatReport, error) {
	ctx, done, err := a.begin()
	if err != nil {
		return api.CompatReport{}, coded(err)
	}
	defer done()
	path, err := a.releases.Fetch(ctx, tag, a.reporter())
	if err != nil {
		return api.CompatReport{}, coded(err)
	}
	r, err := a.unit.CheckCompat(ctx, path, a.reporter())
	return r, coded(err)
}

// Install installs or updates to a release. The UI has asked for confirmation before.
func (a *App) Install(tag string) (api.InstallResult, error) {
	ctx, done, err := a.begin()
	if err != nil {
		return api.InstallResult{}, coded(err)
	}
	defer done()
	path, err := a.releases.Fetch(ctx, tag, a.reporter())
	if err != nil {
		return api.InstallResult{}, coded(err)
	}
	r, err := a.unit.Install(ctx, path, strings.TrimPrefix(tag, "v"), a.reporter())
	return r, coded(err)
}

// Uninstall removes CarPlay from the unit.
func (a *App) Uninstall(keepSettings bool) (api.InstallResult, error) {
	ctx, done, err := a.begin()
	if err != nil {
		return api.InstallResult{}, coded(err)
	}
	defer done()
	r, err := a.unit.Uninstall(ctx, keepSettings, a.reporter())
	return r, coded(err)
}

// Restart restarts the head unit.
func (a *App) Restart() error { return coded(a.unit.Restart(a.ctx)) }

// SaveLogs asks for a file name and saves a redacted log zip. Returns "" if the user cancelled.
func (a *App) SaveLogs() (string, error) {
	ctx, done, err := a.begin()
	if err != nil {
		return "", coded(err)
	}
	defer done()
	path, err := runtime.SaveFileDialog(a.ctx, runtime.SaveDialogOptions{
		DefaultFilename: "entrynav2-logs-" + time.Now().Format("20060102-150405") + ".zip",
		Filters:         []runtime.FileFilter{{DisplayName: "ZIP (*.zip)", Pattern: "*.zip"}},
	})
	if err != nil || path == "" {
		return "", coded(err)
	}
	if err := a.unit.SaveLogs(ctx, path, version, a.reporter()); err != nil {
		return "", coded(err)
	}
	return path, nil
}

// CheckAppUpdate looks for a newer version of this app.
func (a *App) CheckAppUpdate(includePrerelease bool) (api.AppUpdate, error) {
	u, err := a.updater.Check(a.ctx, includePrerelease)
	return u, coded(err)
}

// InstallAppUpdate replaces this app with the update found last and starts it again.
func (a *App) InstallAppUpdate() error {
	ctx, done, err := a.begin()
	if err != nil {
		return coded(err)
	}
	defer done()
	if err := a.updater.Install(ctx, a.reporter()); err != nil {
		return coded(err)
	}
	runtime.Quit(a.ctx)
	return nil
}

// OpenURL opens a page of the project in the browser.
func (a *App) OpenURL(url string) error {
	if !strings.HasPrefix(url, "https://github.com/oguzkarcan/EntryNav2-CarPlay") {
		return api.E(api.ErrInvalidInput, "")
	}
	runtime.BrowserOpenURL(a.ctx, url)
	return nil
}
