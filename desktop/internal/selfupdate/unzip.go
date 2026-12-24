package selfupdate

import (
	"archive/zip"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"strings"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const (
	bundleName  = "EntryNav2 CarPlay Installer.app"
	maxEntries  = 10000
	maxUnpacked = 1 << 30
)

// unzipApp unpacks the bundle into the new folder dir and returns its path. Every entry must be
// in the bundle, and links must stay in it.
func unzipApp(zipFile, dir string) (string, error) {
	z, err := zip.OpenReader(zipFile)
	if err != nil {
		return "", badZip(err.Error())
	}
	defer z.Close()
	if len(z.File) > maxEntries {
		return "", badZip("too many files")
	}
	if err := os.Mkdir(dir, 0o755); err != nil {
		return "", err
	}
	root, err := os.OpenRoot(dir) // refuses to leave dir, also through a link
	if err != nil {
		return "", err
	}
	defer root.Close()

	left := int64(maxUnpacked)
	links := map[string]string{}
	for _, f := range z.File {
		name := strings.TrimSuffix(f.Name, "/")
		if strings.HasPrefix(f.Name, "__MACOSX/") || strings.HasPrefix(path.Base(name), "._") {
			continue // extended attributes stored by ditto; as files they would break the code signature
		}
		if strings.ContainsAny(name, "\\\x00") || path.Clean(name) != name || !filepath.IsLocal(name) ||
			(name != bundleName && !strings.HasPrefix(name, bundleName+"/")) {
			return "", badZip(fmt.Sprintf("bad name %q", f.Name))
		}
		mode := f.Mode()
		switch {
		case mode.IsDir():
			err = root.MkdirAll(name, 0o755)
		case mode&fs.ModeSymlink != 0:
			links[name], err = linkTarget(f, name)
		case mode.IsRegular():
			err = unzipFile(root, f, name, &left)
		default:
			err = badZip(fmt.Sprintf("%q is not a file, folder or link", f.Name))
		}
		if err != nil {
			return "", err
		}
	}
	// Links come last, so no file is written through one.
	for name, target := range links {
		if err := root.MkdirAll(path.Dir(name), 0o755); err != nil {
			return "", err
		}
		if err := root.Symlink(target, name); err != nil {
			return "", err
		}
	}
	// The text of a link can look harmless and still leave the bundle through another link.
	app := filepath.Join(dir, bundleName)
	realApp, err := filepath.EvalSymlinks(app)
	if err != nil {
		return "", badZip("no app in the archive")
	}
	for name := range links {
		p, err := filepath.EvalSymlinks(filepath.Join(dir, name))
		if err != nil || !inside(realApp, p) {
			return "", badZip(fmt.Sprintf("link %q leaves the app", name))
		}
	}
	return app, nil
}

func badZip(why string) error { return api.E(api.ErrSignature, "update archive: "+why) }

func linkTarget(f *zip.File, name string) (string, error) {
	r, err := f.Open()
	if err != nil {
		return "", badZip(err.Error())
	}
	defer r.Close()
	b, err := io.ReadAll(io.LimitReader(r, 1025))
	if err != nil {
		return "", badZip(err.Error())
	}
	target := string(b)
	full := path.Join(path.Dir(name), target)
	if name == bundleName || target == "" || len(target) > 1024 || path.IsAbs(target) || strings.ContainsAny(target, "\\\x00") ||
		(full != bundleName && !strings.HasPrefix(full, bundleName+"/")) {
		return "", badZip(fmt.Sprintf("link %q leaves the app", name))
	}
	return target, nil
}

func unzipFile(root *os.Root, f *zip.File, name string, left *int64) error {
	if err := root.MkdirAll(path.Dir(name), 0o755); err != nil {
		return err
	}
	perm := fs.FileMode(0o644)
	if f.Mode()&0o111 != 0 {
		perm = 0o755
	}
	in, err := f.Open()
	if err != nil {
		return badZip(err.Error())
	}
	defer in.Close()
	out, err := root.OpenFile(name, os.O_WRONLY|os.O_CREATE|os.O_EXCL, perm)
	if err != nil {
		return err
	}
	n, err := io.Copy(out, io.LimitReader(in, *left+1))
	*left -= n
	if err = errors.Join(err, out.Close()); err != nil {
		return err
	}
	if *left < 0 {
		return badZip("too large")
	}
	return nil
}
