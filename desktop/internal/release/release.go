// Package release lists, downloads and verifies the CarPlay releases.
package release

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"time"

	"golang.org/x/mod/semver"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/release/gh"
)

const (
	sumsName   = "SHA256SUMS"
	maxArchive = 64 << 20
	maxSums    = 64 << 10
)

// Store holds the downloaded releases in one folder.
type Store struct {
	dir string
	gh  *gh.Client
	mu  sync.Mutex // one download at a time
}

// New uses cacheDir, which is created when it is needed.
func New(cacheDir string) *Store { return newStore(cacheDir, nil) }

func newStore(dir string, transport http.RoundTripper) *Store {
	return &Store{dir: dir, gh: gh.New(filepath.Join(dir, "releases.json"), transport)}
}

func archiveName(tag string) string { return "entrynav2-carplay-" + tag + "-armhf.tar.gz" }

func channel(r gh.Release) string {
	suffix := semver.Prerelease(r.TagName)
	switch {
	case suffix == "" && !r.Prerelease:
		return "stable"
	case strings.HasPrefix(suffix, "-beta"):
		return "beta"
	}
	return "prerelease"
}

// installable tells if a release can be installed over SSH by this app.
func installable(r gh.Release) (archive, sums gh.Asset, ok bool) {
	if r.Draft || !gh.ValidVersion(r.TagName) {
		return
	}
	archive, ok1 := r.Asset(archiveName(r.TagName))
	sums, ok2 := r.Asset(sumsName)
	return archive, sums, ok1 && ok2
}

// List returns the installable releases, newest first.
func (s *Store) List(ctx context.Context) (api.ReleaseList, error) {
	all, err := s.gh.Releases(ctx)
	if err != nil && (all == nil || isCancelled(err)) {
		return api.ReleaseList{}, err
	}
	list := api.ReleaseList{Offline: err != nil, Releases: []api.Release{}}
	for _, r := range all {
		archive, _, ok := installable(r)
		if !ok {
			continue
		}
		name := r.Name
		if name == "" {
			name = r.TagName
		}
		list.Releases = append(list.Releases, api.Release{
			Tag:         r.TagName,
			Name:        name,
			Channel:     channel(r),
			PublishedAt: r.PublishedAt,
			Notes:       r.Body,
			URL:         gh.ReleaseURL(r.TagName),
			Size:        archive.Size,
			Downloaded:  s.cached(r.TagName, archive.SHA256()),
		})
	}
	slices.SortStableFunc(list.Releases, func(a, b api.Release) int { return semver.Compare(b.Tag, a.Tag) })
	if i := slices.IndexFunc(list.Releases, func(r api.Release) bool { return r.Channel == "stable" }); i >= 0 {
		list.Releases[i].Latest = true
	}
	return list, nil
}

func isCancelled(err error) bool {
	var e *api.Error
	return errors.As(err, &e) && e.Code == api.ErrCancelled
}

func (s *Store) archivePath(tag string) string { return filepath.Join(s.dir, archiveName(tag)) }

// cached hashes the stored archive again and compares it with the hash stored at download time.
// want is the hash GitHub reports now, or "" if it is not known. If the file of a release was
// replaced on GitHub, the old copy no longer counts.
func (s *Store) cached(tag, want string) bool {
	path := s.archivePath(tag)
	b, err := os.ReadFile(path + ".sha256")
	if err != nil {
		return false
	}
	stored := strings.TrimSpace(string(b))
	if !gh.ValidSHA256(stored) || (want != "" && stored != want) {
		return false
	}
	f, err := os.Open(path)
	if err != nil {
		return false
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return false
	}
	return hex.EncodeToString(h.Sum(nil)) == stored
}

// Fetch returns the path of the verified archive of a release and downloads it if needed.
func (s *Store) Fetch(ctx context.Context, tag string, r api.Reporter) (path string, err error) {
	if !gh.ValidVersion(tag) {
		return "", api.E(api.ErrInvalidInput, "release tag")
	}
	progress := func(state string, percent int) {
		if r.Progress != nil {
			r.Progress(api.Progress{Step: "download", State: state, Percent: percent})
		}
	}
	defer func() {
		if err != nil {
			progress("failed", -1)
		} else {
			progress("done", 100)
		}
	}()
	progress("running", -1)

	s.mu.Lock()
	defer s.mu.Unlock()
	path = s.archivePath(tag)

	all, listErr := s.gh.Releases(ctx)
	if listErr != nil && isCancelled(listErr) {
		return "", listErr
	}
	i := slices.IndexFunc(all, func(r gh.Release) bool { return r.TagName == tag })
	if i < 0 {
		// Not in the list, or no list at all: a verified copy is still good.
		if s.cached(tag, "") {
			return path, nil
		}
		if listErr != nil {
			return "", listErr
		}
		return "", api.E(api.ErrInvalidInput, "unknown release "+tag)
	}
	archive, sums, ok := installable(all[i])
	if !ok {
		return "", api.E(api.ErrInvalidInput, "release "+tag+" has no archive")
	}
	digest := archive.SHA256()
	if s.cached(tag, digest) {
		return path, nil
	}
	if digest == "" || sums.SHA256() == "" {
		return "", api.E(api.ErrChecksum, "GitHub reports no hash for "+tag)
	}
	if archive.Size <= 0 || archive.Size > maxArchive {
		return "", api.E(api.ErrChecksum, "unexpected archive size")
	}
	if err := os.MkdirAll(s.dir, 0o700); err != nil {
		return "", err
	}
	s.removeOldTemp()

	b, err := s.gh.Get(ctx, tag, sums, maxSums)
	if err != nil {
		return "", err
	}
	if h := sha256.Sum256(b); hex.EncodeToString(h[:]) != sums.SHA256() {
		return "", api.E(api.ErrChecksum, sumsName)
	}
	if fromSums, ok := findSum(string(b), archive.Name); !ok || fromSums != digest {
		return "", api.E(api.ErrChecksum, sumsName+" and GitHub do not agree on "+archive.Name)
	}
	if r.Log != nil {
		r.Log("Downloading " + archive.Name)
	}
	tmp, err := s.gh.Save(ctx, tag, archive.Name, archive.Size, digest, s.dir, func(p int) { progress("running", p) })
	if err != nil {
		return "", err
	}
	defer os.Remove(tmp)
	// The hash goes first: an archive without its hash would not count, and an old archive
	// with a new hash does not count either.
	if err := gh.WriteFile(path+".sha256", []byte(digest+"\n")); err != nil {
		return "", err
	}
	if err := os.Rename(tmp, path); err != nil {
		return "", err
	}
	return path, nil
}

// findSum reads the hash of one file from sha256sum output. Two different hashes for one name
// are an error.
func findSum(sums, name string) (string, bool) {
	found := ""
	for line := range strings.Lines(sums) {
		f := strings.Fields(line)
		if len(f) != 2 || strings.TrimPrefix(strings.TrimPrefix(f[1], "*"), "./") != name {
			continue
		}
		h := strings.ToLower(f[0])
		if !gh.ValidSHA256(h) || (found != "" && found != h) {
			return "", false
		}
		found = h
	}
	return found, found != ""
}

// removeOldTemp removes what a crashed download left behind.
func (s *Store) removeOldTemp() {
	files, _ := filepath.Glob(filepath.Join(s.dir, gh.TempPrefix+"*"))
	for _, f := range files {
		if st, err := os.Lstat(f); err == nil && time.Since(st.ModTime()) > 24*time.Hour {
			os.Remove(f)
		}
	}
}
