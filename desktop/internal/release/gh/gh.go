// Package gh reads the releases of the project from GitHub and downloads their files.
// Only https and only GitHub hosts are allowed, also after a redirect.
package gh

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"

	"golang.org/x/mod/semver"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const (
	// RepoURL is the project page.
	RepoURL = "https://github.com/oguzkarcan/EntryNav2-CarPlay"

	listURL = "https://api.github.com/repos/oguzkarcan/EntryNav2-CarPlay/releases?per_page=100"

	maxPages     = 20
	maxPageBytes = 16 << 20
	apiTimeout   = 30 * time.Second
	stallTimeout = 60 * time.Second
	// GitHub answers with max-age=60. A 304 still counts against the limit without a login,
	// so do not ask again inside that time.
	freshFor = 60 * time.Second
)

// Asset is one file of a release.
type Asset struct {
	Name   string `json:"name"`
	Size   int64  `json:"size"`
	Digest string `json:"digest"` // "sha256:<hex>"
	State  string `json:"state"`
}

// SHA256 returns the hash GitHub calculated, or "".
func (a Asset) SHA256() string {
	h, ok := strings.CutPrefix(a.Digest, "sha256:")
	if !ok || !ValidSHA256(h) {
		return ""
	}
	return strings.ToLower(h)
}

// Release is the part of GitHub's answer we use.
type Release struct {
	TagName     string  `json:"tag_name"`
	Name        string  `json:"name"`
	Body        string  `json:"body"`
	Draft       bool    `json:"draft"`
	Prerelease  bool    `json:"prerelease"`
	PublishedAt string  `json:"published_at"`
	Assets      []Asset `json:"assets"`
}

// Asset finds a completely uploaded file by its exact name.
func (r Release) Asset(name string) (Asset, bool) {
	for _, a := range r.Assets {
		if a.Name == name && (a.State == "" || a.State == "uploaded") {
			return a, true
		}
	}
	return Asset{}, false
}

// ReleaseURL is the web page of a release.
func ReleaseURL(tag string) string { return RepoURL + "/releases/tag/" + tag }

var (
	versionRE = regexp.MustCompile(`^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$`)
	sha256RE  = regexp.MustCompile(`^[0-9a-fA-F]{64}$`)
)

// ValidVersion accepts vX.Y.Z with an optional pre-release part. Such a string is safe in a file name.
func ValidVersion(v string) bool {
	return len(v) <= 64 && versionRE.MatchString(v) && semver.IsValid(v)
}

// ValidSHA256 tells if s is a SHA-256 in hex.
func ValidSHA256(s string) bool { return sha256RE.MatchString(s) }

// Client talks to GitHub.
type Client struct {
	cacheFile string
	api       *http.Client
	files     *http.Client

	mu    sync.Mutex
	cache *listCache
}

type listCache struct {
	FetchedAt time.Time `json:"fetchedAt"`
	Pages     []page    `json:"pages"`
}

type page struct {
	URL      string    `json:"url"`
	ETag     string    `json:"etag"`
	Next     string    `json:"next"`
	Releases []Release `json:"releases"`
}

// New makes a client. cacheFile keeps the release list; "" keeps it in memory only.
// A nil transport means the normal network; tests pass their own.
func New(cacheFile string, transport http.RoundTripper) *Client {
	if transport == nil {
		t := http.DefaultTransport.(*http.Transport).Clone()
		t.ResponseHeaderTimeout = apiTimeout
		transport = t
	}
	return &Client{
		cacheFile: cacheFile,
		api:       &http.Client{Transport: guard{transport, isAPIHost}, Timeout: apiTimeout},
		files:     &http.Client{Transport: guard{transport, isFileHost}},
	}
}

// guard checks every request, so it also sees each redirect.
type guard struct {
	next    http.RoundTripper
	allowed func(host string) bool
}

func isAPIHost(h string) bool { return h == "api.github.com" }

func isFileHost(h string) bool {
	return h == "github.com" || strings.HasSuffix(h, ".githubusercontent.com")
}

func (g guard) RoundTrip(r *http.Request) (*http.Response, error) {
	u := r.URL
	if u.Scheme != "https" || u.User != nil || (u.Port() != "" && u.Port() != "443") ||
		!g.allowed(strings.ToLower(u.Hostname())) {
		return nil, api.E(api.ErrInternal, "blocked address "+u.Scheme+"://"+u.Host)
	}
	return g.next.RoundTrip(r)
}

// Releases returns all releases. If GitHub cannot be asked it returns the error together with
// the cached list, which is nil when there is none.
func (c *Client) Releases(ctx context.Context) ([]Release, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.cache == nil {
		c.cache = c.readCache()
	}
	if age := time.Since(c.cache.FetchedAt); len(c.cache.Pages) > 0 && age >= 0 && age < freshFor {
		return c.cache.all(), nil
	}
	fresh := &listCache{FetchedAt: time.Now()}
	for next := listURL; next != ""; {
		if len(fresh.Pages) == maxPages {
			return c.cache.all(), api.E(api.ErrInternal, "too many release pages")
		}
		p, err := c.getPage(ctx, next)
		if err != nil {
			return c.cache.all(), err
		}
		fresh.Pages = append(fresh.Pages, p)
		next = p.Next
	}
	c.cache = fresh
	c.writeCache()
	return fresh.all(), nil
}

func (l *listCache) all() []Release {
	var out []Release
	for _, p := range l.Pages {
		out = append(out, p.Releases...)
	}
	return out
}

func (c *Client) getPage(ctx context.Context, link string) (page, error) {
	req, err := newRequest(ctx, link)
	if err != nil {
		return page{}, err
	}
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("X-GitHub-Api-Version", "2022-11-28")
	var old page
	for _, p := range c.cache.Pages {
		if p.URL == link && p.ETag != "" {
			old = p
			req.Header.Set("If-None-Match", p.ETag)
		}
	}
	resp, err := c.api.Do(req)
	if err != nil {
		return page{}, netError(ctx, err)
	}
	defer resp.Body.Close()
	if resp.StatusCode == http.StatusNotModified && old.URL != "" {
		return old, nil
	}
	if err := statusError(resp); err != nil {
		return page{}, err
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxPageBytes+1))
	if err != nil {
		return page{}, netError(ctx, err)
	}
	if len(body) > maxPageBytes {
		return page{}, api.E(api.ErrInternal, "release list is too large")
	}
	p := page{URL: link, ETag: resp.Header.Get("ETag"), Next: nextLink(resp.Header.Get("Link"))}
	if err := json.Unmarshal(body, &p.Releases); err != nil {
		return page{}, api.E(api.ErrInternal, "release list: "+err.Error())
	}
	return p, nil
}

// nextLink finds the rel="next" address in a Link header.
func nextLink(header string) string {
	for part := range strings.SplitSeq(header, ",") {
		addr, params, ok := strings.Cut(part, ";")
		addr = strings.TrimSpace(addr)
		if ok && strings.Contains(params, `rel="next"`) &&
			strings.HasPrefix(addr, "<") && strings.HasSuffix(addr, ">") {
			return addr[1 : len(addr)-1]
		}
	}
	return ""
}

func (c *Client) readCache() *listCache {
	l := &listCache{}
	if c.cacheFile == "" {
		return l
	}
	b, err := os.ReadFile(c.cacheFile)
	if err != nil || json.Unmarshal(b, l) != nil {
		return &listCache{} // a damaged cache is the same as no cache
	}
	return l
}

// writeCache is best effort: without a cache file only the offline list is missing.
func (c *Client) writeCache() {
	if c.cacheFile == "" {
		return
	}
	if b, err := json.Marshal(c.cache); err == nil && os.MkdirAll(filepath.Dir(c.cacheFile), 0o700) == nil {
		_ = WriteFile(c.cacheFile, b)
	}
}

// WriteFile replaces a small file in one step.
func WriteFile(path string, data []byte) error {
	f, err := os.CreateTemp(filepath.Dir(path), TempPrefix+"*")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	_, err = f.Write(data)
	if err = errors.Join(err, f.Sync(), f.Close()); err != nil {
		return err
	}
	return os.Rename(f.Name(), path)
}

// TempPrefix starts the name of every temporary file of this package.
const TempPrefix = ".download-"

// Get downloads a small file of a release into memory.
func (c *Client) Get(ctx context.Context, tag string, a Asset, limit int64) ([]byte, error) {
	if a.Size <= 0 || a.Size > limit {
		return nil, api.E(api.ErrChecksum, fmt.Sprintf("%s: unexpected size %d", a.Name, a.Size))
	}
	var b bytes.Buffer
	if err := c.download(ctx, tag, a.Name, a.Size, &b, nil); err != nil {
		return nil, err
	}
	return b.Bytes(), nil
}

// Save downloads a file of a release into a new temporary file in dir and checks its size and
// SHA-256. The caller moves or removes the file. On an error nothing is left behind.
func (c *Client) Save(ctx context.Context, tag, name string, size int64, sum, dir string, percent func(int)) (string, error) {
	f, err := os.CreateTemp(dir, TempPrefix+"*")
	if err != nil {
		return "", err
	}
	h := sha256.New()
	err = c.download(ctx, tag, name, size, io.MultiWriter(f, h), percent)
	if err == nil {
		err = f.Sync()
	}
	if cerr := f.Close(); err == nil {
		err = cerr
	}
	if err == nil && !strings.EqualFold(hex.EncodeToString(h.Sum(nil)), sum) {
		err = api.E(api.ErrChecksum, name)
	}
	if err != nil {
		os.Remove(f.Name())
		return "", err
	}
	return f.Name(), nil
}

// download writes exactly size bytes to w or fails.
func (c *Client) download(ctx context.Context, tag, name string, size int64, w io.Writer, percent func(int)) error {
	// The transfer has no total time limit, but it must not stand still.
	dctx, cancel := context.WithCancel(ctx)
	defer cancel()
	watchdog := time.AfterFunc(stallTimeout, cancel)
	defer watchdog.Stop()

	req, err := newRequest(dctx, RepoURL+"/releases/download/"+url.PathEscape(tag)+"/"+url.PathEscape(name))
	if err != nil {
		return err
	}
	req.Header.Set("Accept-Encoding", "identity")
	resp, err := c.files.Do(req)
	if err != nil {
		return netError(ctx, err)
	}
	defer resp.Body.Close()
	if err := statusError(resp); err != nil {
		return err
	}
	if resp.ContentLength >= 0 && resp.ContentLength != size {
		return api.E(api.ErrChecksum, name+": wrong size")
	}
	buf := make([]byte, 64<<10)
	var done int64
	last := -1
	for {
		n, rerr := resp.Body.Read(buf)
		watchdog.Reset(stallTimeout)
		done += int64(n)
		if done > size {
			return api.E(api.ErrChecksum, name+": larger than announced")
		}
		if _, err := w.Write(buf[:n]); err != nil {
			return err
		}
		if p := int(done * 100 / size); percent != nil && p != last {
			last = p
			percent(p)
		}
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			return netError(ctx, rerr)
		}
	}
	if done != size {
		return api.E(api.ErrChecksum, name+": incomplete")
	}
	return nil
}

func newRequest(ctx context.Context, link string) (*http.Request, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, link, nil)
	if err != nil {
		return nil, api.E(api.ErrInternal, "bad address")
	}
	req.Header.Set("User-Agent", "EntryNav2-CarPlay-Installer")
	return req, nil
}

func statusError(resp *http.Response) error {
	s := resp.StatusCode
	switch {
	case s == http.StatusOK:
		return nil
	case s == http.StatusTooManyRequests,
		s == http.StatusForbidden && (resp.Header.Get("X-RateLimit-Remaining") == "0" || resp.Header.Get("Retry-After") != ""):
		return api.E(api.ErrRateLimited, "")
	case s >= 500:
		return api.E(api.ErrOffline, fmt.Sprintf("HTTP %d", s))
	}
	return api.E(api.ErrInternal, fmt.Sprintf("GitHub: HTTP %d", s))
}

// netError gives a transport error a code. ctx is the caller's context.
func netError(ctx context.Context, err error) error {
	var coded *api.Error
	if errors.As(err, &coded) {
		return coded
	}
	if errors.Is(ctx.Err(), context.Canceled) {
		return api.E(api.ErrCancelled, "")
	}
	// *url.Error repeats the address, which can hold a download token.
	var ue *url.Error
	if errors.As(err, &ue) {
		err = ue.Err
	}
	return api.E(api.ErrOffline, err.Error())
}
