package unit

import (
	"archive/tar"
	"compress/gzip"
	"crypto/md5"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"regexp"
	"strings"
)

const (
	maxArchive  = 64 << 20
	maxUnpacked = 128 << 20
	pluginDir   = "install-root/opt/hmi/data/ro/Plugins/EntryCarPlay/"
)

var requiredFiles = []string{
	"install-root/opt/carplay/carplayd",
	pluginDir + "EntryCarPlay",
	pluginDir + "libEntryCarPlay.so",
	pluginDir + "EntryCarPlay.manifest",
	pluginDir + "EntryCarPlay.xml",
	"deploy/install.sh",
	"deploy/uninstall.sh",
	"deploy/entry-carplay.service",
	"deploy/99-ipod_entrycarplay-usbcfg.rules",
}

var reSafeName = regexp.MustCompile(`^[A-Za-z0-9._/+-]+$`)

// archive is a release package that passed the checks.
type archive struct {
	data     []byte
	unpacked int64
}

// sums are the forms the unit can answer with (see digest in common.sh).
func sums(b []byte) map[string]string {
	s, m := sha256.Sum256(b), md5.Sum(b)
	return map[string]string{
		"sha256": hex.EncodeToString(s[:]),
		"md5":    hex.EncodeToString(m[:]),
		"size":   fmt.Sprint(len(b)),
	}
}

// digestMatches checks a "sha256 <hex> -" line from the unit.
func digestMatches(b []byte, line string) bool {
	f := strings.Fields(line)
	return len(f) >= 2 && sums(b)[f[0]] == f[1]
}

// readArchive reads the package and refuses everything that install.sh does not need, so that
// unpacking it as root cannot write outside the staging directory.
func readArchive(file string) (*archive, error) {
	f, err := os.Open(file)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, maxArchive+1))
	if err != nil {
		return nil, err
	}
	if len(data) > maxArchive {
		return nil, errors.New("the package is too large")
	}
	a := &archive{data: data}
	gz, err := gzip.NewReader(strings.NewReader(string(data)))
	if err != nil {
		return nil, fmt.Errorf("not a .tar.gz file: %w", err)
	}
	seen := map[string][32]byte{}
	tr := tar.NewReader(gz)
	for {
		h, err := tr.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return nil, fmt.Errorf("damaged package: %w", err)
		}
		name, err := safeName(h.Name)
		if err != nil {
			return nil, err
		}
		switch h.Typeflag {
		case tar.TypeDir:
			continue
		case tar.TypeReg:
		default:
			return nil, fmt.Errorf("%q is not a normal file", h.Name)
		}
		if !strings.HasPrefix(name, "install-root/") && !strings.HasPrefix(name, "deploy/") {
			return nil, fmt.Errorf("unexpected file %q", h.Name)
		}
		if _, ok := seen[name]; ok {
			return nil, fmt.Errorf("%q is in the package twice", h.Name)
		}
		if a.unpacked += h.Size; h.Size < 0 || a.unpacked > maxUnpacked {
			return nil, errors.New("the package is too large")
		}
		sum := sha256.New()
		n, err := io.Copy(sum, tr)
		if err != nil {
			return nil, fmt.Errorf("damaged package: %w", err)
		}
		if n == 0 {
			return nil, fmt.Errorf("%q is empty", h.Name)
		}
		seen[name] = [32]byte(sum.Sum(nil))
	}
	if _, err := io.Copy(io.Discard, gz); err != nil { // checks the gzip checksum
		return nil, fmt.Errorf("damaged package: %w", err)
	}
	for _, r := range requiredFiles {
		if _, ok := seen[r]; !ok {
			return nil, fmt.Errorf("%s is missing", r)
		}
	}
	// iDrive loads both names; they must be the same file.
	if seen[pluginDir+"EntryCarPlay"] != seen[pluginDir+"libEntryCarPlay.so"] {
		return nil, errors.New("EntryCarPlay and libEntryCarPlay.so are different")
	}
	return a, nil
}

func safeName(n string) (string, error) {
	if !reSafeName.MatchString(n) || strings.HasPrefix(n, "/") {
		return "", fmt.Errorf("unsafe name %q", n)
	}
	for _, p := range strings.Split(n, "/") {
		if p == ".." {
			return "", fmt.Errorf("unsafe name %q", n)
		}
	}
	c := path.Clean(n)
	if c != "." && c != "install-root" && c != "deploy" &&
		!strings.HasPrefix(c, "install-root/") && !strings.HasPrefix(c, "deploy/") {
		return "", fmt.Errorf("unexpected entry %q", n)
	}
	return c, nil
}
