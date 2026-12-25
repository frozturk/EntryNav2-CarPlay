package selfupdate

import (
	"context"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const (
	workPrefix = ".entrynav2-update-"
	oldSuffix  = ".update.old"
)

// oldNames are the names the previous version may get. There is more than one because Windows
// cannot remove the previous version while it still runs.
func oldNames(base string) []string {
	return []string{base + oldSuffix, base + ".update1.old", base + ".update2.old"}
}

// locate finds the file or bundle an update must replace.
func (u *Updater) locate() (string, error) {
	no := func(why string) (string, error) { return "", api.E(api.ErrUpdateLocation, why) }
	exe, err := u.sys.executable()
	if err != nil {
		return no(err.Error())
	}
	if real, err := filepath.EvalSymlinks(exe); err == nil {
		exe = real
	}
	switch u.sys.goos {
	case "darwin":
		// <name>.app/Contents/MacOS/<program>
		macos := filepath.Dir(exe)
		contents := filepath.Dir(macos)
		app := filepath.Dir(contents)
		if filepath.Base(macos) != "MacOS" || filepath.Base(contents) != "Contents" || filepath.Ext(app) != ".app" {
			return no("not running from an app bundle")
		}
		// macOS runs a quarantined app from a random read-only copy.
		if strings.Contains(app, "/AppTranslocation/") {
			return no("macOS runs a temporary copy; move the app to the Applications folder first")
		}
		return app, nil
	case "windows":
		return exe, nil
	case "linux":
		image, mount := u.env("APPIMAGE"), u.env("APPDIR")
		if !filepath.IsAbs(image) || !filepath.IsAbs(mount) {
			return no("not running from an AppImage")
		}
		// The variables are inherited: started from another AppImage they name that one.
		if real, err := filepath.EvalSymlinks(mount); err == nil {
			mount = real
		}
		if !inside(mount, exe) {
			return no("APPIMAGE belongs to another program")
		}
		image, err := filepath.EvalSymlinks(image)
		if err != nil {
			return no(err.Error())
		}
		if st, err := os.Stat(image); err != nil || !st.Mode().IsRegular() {
			return no("APPIMAGE is not a file")
		}
		return image, nil
	}
	return no("unsupported system " + u.sys.goos)
}

func (u *Updater) env(name string) string {
	for _, kv := range u.sys.environ() {
		if v, ok := strings.CutPrefix(kv, name+"="); ok {
			return v
		}
	}
	return ""
}

// inside tells if path is dir or below it. Both must be clean.
func inside(dir, path string) bool {
	rel, err := filepath.Rel(dir, path)
	return err == nil && filepath.IsLocal(rel)
}

func (u *Updater) replaceMac(ctx context.Context, app, zipFile, work string) error {
	fresh, err := unzipApp(zipFile, filepath.Join(work, "new"))
	if err != nil {
		return err
	}
	if err := u.sys.run(ctx, "/usr/bin/codesign", "--verify", "--deep", fresh); err != nil {
		return api.E(api.ErrSignature, err.Error())
	}
	return swap(ctx, app, fresh, func() error {
		// The swap is done, so a cancel must not stop the start any more.
		c, cancel := context.WithTimeout(context.WithoutCancel(ctx), time.Minute)
		defer cancel()
		return u.sys.run(c, "/usr/bin/open", "-n", app)
	})
}

func (u *Updater) replaceWindows(ctx context.Context, exe, fresh string) error {
	return swap(ctx, exe, fresh, func() error { return u.sys.start(exe, u.sys.environ()) })
}

// swap moves the old version aside, puts the new one in its place and starts it. If a step
// fails the old version goes back.
func swap(ctx context.Context, target, fresh string, start func() error) error {
	old, err := freeOldName(target)
	if err != nil {
		return err
	}
	if err := ctx.Err(); err != nil {
		return err
	}
	if err := rename(target, old); err != nil {
		return locationError(err)
	}
	if err := rename(fresh, target); err != nil {
		return rollback(locationError(err), old, target)
	}
	if err := start(); err != nil {
		// Back to the work folder, which is removed at the end.
		if merr := rename(target, fresh); merr != nil {
			return errors.Join(err, merr)
		}
		return rollback(err, old, target)
	}
	return nil
}

func rollback(cause error, old, target string) error {
	if err := rename(old, target); err != nil {
		return api.E(api.ErrInternal, fmt.Sprintf("%v; the previous version is now %s: %v", cause, old, err))
	}
	return cause
}

func locationError(err error) error {
	if errors.Is(err, fs.ErrPermission) {
		return api.E(api.ErrUpdateLocation, err.Error())
	}
	return err
}

func freeOldName(target string) (string, error) {
	dir, base := filepath.Split(target)
	for _, n := range oldNames(base) {
		p := filepath.Join(dir, n)
		if os.RemoveAll(p) != nil {
			continue
		}
		if _, err := os.Lstat(p); errors.Is(err, fs.ErrNotExist) {
			return p, nil
		}
	}
	return "", api.E(api.ErrInternal, "cannot remove an earlier version in "+dir)
}

// rename tries again for a second: on Windows a virus scanner can hold a new file for a moment.
func rename(from, to string) error {
	var err error
	for range 5 {
		if err = os.Rename(from, to); err == nil || errors.Is(err, fs.ErrNotExist) {
			return err
		}
		time.Sleep(200 * time.Millisecond)
	}
	return err
}

// replaceLinux keeps a second name for the old file and renames the new one over it, so there
// is a complete AppImage under the normal name at every moment.
func (u *Updater) replaceLinux(ctx context.Context, image, fresh string) error {
	if err := os.Chmod(fresh, 0o755); err != nil {
		return err
	}
	old, err := freeOldName(image)
	if err != nil {
		return err
	}
	if err := os.Link(image, old); err != nil {
		// Some file systems have no hard links.
		if err := copyFile(image, old); err != nil {
			os.Remove(old)
			return err
		}
	}
	if err := ctx.Err(); err != nil {
		os.Remove(old)
		return err
	}
	if err := os.Rename(fresh, image); err != nil {
		os.Remove(old)
		return locationError(err)
	}
	if err := u.sys.start(image, cleanEnv(u.sys.environ())); err != nil {
		return rollback(err, old, image)
	}
	return nil
}

func copyFile(from, to string) error {
	in, err := os.Open(from)
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := os.OpenFile(to, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o755)
	if err != nil {
		return err
	}
	_, err = io.Copy(out, in)
	return errors.Join(err, out.Sync(), out.Close())
}

// cleanEnv removes what the AppImage runtime added: its own variables and every path into the
// mounted image, which goes away when this app quits.
func cleanEnv(env []string) []string {
	mount := ""
	for _, kv := range env {
		if v, ok := strings.CutPrefix(kv, "APPDIR="); ok {
			mount = strings.TrimRight(v, "/")
		}
	}
	var out []string
	for _, kv := range env {
		name, value, _ := strings.Cut(kv, "=")
		switch name {
		case "APPIMAGE", "APPDIR", "ARGV0", "OWD":
			continue
		}
		if mount != "" && strings.Contains(value, mount) {
			var keep []string
			for p := range strings.SplitSeq(value, ":") {
				if p != mount && !strings.HasPrefix(p, mount+"/") {
					keep = append(keep, p)
				}
			}
			if strings.Join(keep, "") == "" {
				continue
			}
			kv = name + "=" + strings.Join(keep, ":")
		}
		out = append(out, kv)
	}
	return out
}
