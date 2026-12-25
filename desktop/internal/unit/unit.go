// Package unit finds the EntryNav2 head unit, talks to it over SSH and installs, updates, removes
// and diagnoses CarPlay on it.
//
// Every command sent to the unit is a fixed script from the scripts directory. What the user types
// (host, port, password) never becomes part of a command.
package unit

import (
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

// DefaultPassword is the root password of almost every EntryNav2 unit.
const DefaultPassword = "Entry0?Evo!1"

const (
	shortCommand   = 15 * time.Second
	versionCommand = 5 * time.Second
	compatCommand  = 60 * time.Second
	longCommand    = 2 * time.Minute
)

// Client is the connection to one head unit. It is safe for concurrent use.
type Client struct {
	dataDir string
	net     network
	pins    *pinStore

	reconnectFor time.Duration // how long a running job is looked for after a broken connection
	pollEvery    time.Duration
	jobLimit     time.Duration
	maxLog       int // bytes of each log file in SaveLogs

	op     sync.Mutex // held by the operations that use the staging directory or change the unit
	dialMu sync.Mutex // one connection attempt at a time

	mu     sync.Mutex
	link   *link
	target *target
	closed chan struct{} // closed by Close; a new one is made by Connect
}

// New returns a client that keeps its host keys and backups in dataDir.
func New(dataDir string) *Client {
	closed := make(chan struct{})
	close(closed)
	return &Client{
		dataDir:      dataDir,
		net:          systemNetwork(),
		pins:         &pinStore{path: filepath.Join(dataDir, "known_hosts.json")},
		reconnectFor: time.Minute,
		pollEvery:    time.Second,
		jobLimit:     10 * time.Minute,
		maxLog:       5 << 20,
		closed:       closed,
	}
}

var reHost = regexp.MustCompile(`^[A-Za-z0-9]([A-Za-z0-9.-]{0,251}[A-Za-z0-9])?$`)

// Connect opens a new connection and replaces the old one.
func (c *Client) Connect(ctx context.Context, req api.ConnectRequest) (api.UnitInfo, error) {
	host := strings.TrimSpace(req.Host)
	if !reHost.MatchString(host) {
		return api.UnitInfo{}, api.E(api.ErrInvalidInput, "host")
	}
	if ip := net.ParseIP(host); ip == nil && strings.Trim(host, "0123456789.") == "" {
		return api.UnitInfo{}, api.E(api.ErrInvalidInput, "host")
	}
	port := req.Port
	if port == 0 {
		port = 22
	}
	if port < 1 || port > 65535 {
		return api.UnitInfo{}, api.E(api.ErrInvalidInput, "port")
	}
	// A running installation must keep its connection.
	if !c.op.TryLock() {
		return api.UnitInfo{}, api.E(api.ErrJobRunning, "")
	}
	defer c.op.Unlock()
	c.dialMu.Lock()
	defer c.dialMu.Unlock()
	t := target{host: host, port: port, password: req.Password}
	c.Close() // after a failed attempt nothing must go to the unit of before
	l, err := c.dial(ctx, t, req.AcceptNewHostKey)
	if err != nil {
		return api.UnitInfo{}, err
	}
	c.mu.Lock()
	c.link, c.target, c.closed = l, &t, make(chan struct{})
	c.mu.Unlock()
	return c.info(ctx, l, t)
}

// Close ends the connection and forgets the password. A job on the unit goes on.
func (c *Client) Close() {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.link != nil {
		c.link.close()
	}
	select {
	case <-c.closed:
	default:
		close(c.closed)
	}
	c.link, c.target = nil, nil
}

// connected returns the open connection. A broken one is opened again with the stored host key.
func (c *Client) connected(ctx context.Context) (*link, target, error) {
	c.mu.Lock()
	l, t := c.link, c.target
	c.mu.Unlock()
	if t == nil {
		return nil, target{}, api.E(api.ErrNotConnected, "")
	}
	if l.alive() {
		return l, *t, nil
	}
	c.dialMu.Lock()
	defer c.dialMu.Unlock()
	c.mu.Lock()
	l, t = c.link, c.target
	closed := c.closed
	c.mu.Unlock()
	if t == nil {
		return nil, target{}, api.E(api.ErrNotConnected, "")
	}
	if l.alive() {
		return l, *t, nil
	}
	dctx, cancel := context.WithCancel(ctx)
	defer cancel()
	go func() {
		select {
		case <-closed:
			cancel()
		case <-dctx.Done():
		}
	}()
	n, err := c.dial(dctx, *t, false)
	if err != nil {
		if ctx.Err() != nil {
			return nil, target{}, ctx.Err()
		}
		var e *api.Error
		if errors.As(err, &e) && (e.Code == api.ErrHostKeyChanged || e.Code == api.ErrAuthFailed) {
			return nil, target{}, err
		}
		return nil, target{}, api.E(api.ErrConnectionLost, err.Error())
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.target != t { // Close was called meanwhile
		n.close()
		return nil, target{}, api.E(api.ErrNotConnected, "")
	}
	c.link = n
	return n, *t, nil
}

// answer is the result of a finished command.
type answer struct {
	code        int
	out, stderr string
}

func (a answer) text() string { return strings.TrimSpace(a.out + "\n" + a.stderr) }

// command runs a script on the current connection and waits at most limit.
func (c *Client) command(ctx context.Context, limit time.Duration, cmd string, in io.Reader) (answer, error) {
	l, _, err := c.connected(ctx)
	if err != nil {
		return answer{}, err
	}
	return runOn(ctx, l, limit, cmd, in)
}

func runOn(ctx context.Context, l *link, limit time.Duration, cmd string, in io.Reader) (answer, error) {
	rctx, cancel := context.WithTimeout(ctx, limit)
	defer cancel()
	var out bytes.Buffer
	code, stderr, err := l.run(rctx, cmd, in, &limited{w: &out, left: 64 << 20})
	a := answer{code: code, out: out.String(), stderr: stderr}
	switch {
	case err == nil:
		return a, nil
	case ctx.Err() != nil:
		return a, ctx.Err()
	case errors.Is(err, errLost):
		return a, api.E(api.ErrConnectionLost, "")
	}
	return a, errTimeout
}

var errTimeout = errors.New("the head unit did not answer in time")

// limited protects the computer's memory.
type limited struct {
	w    io.Writer
	left int
}

func (l *limited) Write(p []byte) (int, error) {
	if l.left -= len(p); l.left < 0 {
		return 0, errors.New("too much output")
	}
	return l.w.Write(p)
}

// Info reads the state of the unit.
func (c *Client) Info(ctx context.Context) (api.UnitInfo, error) {
	l, t, err := c.connected(ctx)
	if err != nil {
		return api.UnitInfo{}, err
	}
	return c.info(ctx, l, t)
}

func (c *Client) info(ctx context.Context, l *link, t target) (api.UnitInfo, error) {
	s, err := readState(ctx, l)
	if err != nil {
		return api.UnitInfo{}, err
	}
	i := api.UnitInfo{
		Host:        t.host,
		Fingerprint: l.fingerprint,
		Firmware:    s["firmware"],
		HasBackup:   s["backup"] == "1",
		JobRunning:  s["job"] == "1",
	}
	if s["installed"] == "1" {
		i.InstalledVersion, err = readVersion(ctx, l, `"$R/$OPT_REL/carplayd"`)
	}
	return i, err
}

// readState runs info.sh: "name=value" lines.
func readState(ctx context.Context, l *link) (map[string]string, error) {
	a, err := runOn(ctx, l, shortCommand, remote("info"), nil)
	if err != nil {
		return nil, err
	}
	m := map[string]string{}
	for line := range strings.Lines(a.out) {
		if k, v, ok := strings.Cut(strings.TrimSpace(line), "="); ok {
			m[k] = strings.TrimSpace(v)
		}
	}
	return m, nil
}

var reVersion = regexp.MustCompile(`\b\d+\.\d+\.\d+[0-9A-Za-z.+-]*`)

// readVersion returns "?" when the program is there but gives no version.
func readVersion(ctx context.Context, l *link, program string) (string, error) {
	a, err := runOn(ctx, l, versionCommand, remote("version", shVar{"CARPLAYD", program}), nil)
	if err != nil && !errors.Is(err, errTimeout) {
		return "", err
	}
	if v := reVersion.FindString(a.out); err == nil && a.code == 0 && v != "" {
		return v, nil
	}
	return "?", nil
}

// ready checks that this is an EntryNav2 unit and that no job runs on it.
func (c *Client) ready(ctx context.Context) (map[string]string, error) {
	l, _, err := c.connected(ctx)
	if err != nil {
		return nil, err
	}
	s, err := readState(ctx, l)
	if err != nil {
		return nil, err
	}
	if s["arch"] != "armv7l" || s["hmi"] != "1" || s["firmware"] == "" {
		return nil, api.E(api.ErrNotEntryNav2, "")
	}
	if s["job"] == "1" {
		return nil, api.E(api.ErrJobRunning, "")
	}
	return s, nil
}

// Restart restarts the head unit. The connection breaks while it does, which is not an error.
func (c *Client) Restart(ctx context.Context) error {
	if !c.op.TryLock() {
		return api.E(api.ErrJobRunning, "")
	}
	defer c.op.Unlock()
	if _, err := c.ready(ctx); err != nil {
		return err
	}
	l, _, err := c.connected(ctx)
	if err != nil {
		return err
	}
	// From here on the user cannot take it back.
	a, err := runOn(context.WithoutCancel(ctx), l, shortCommand, remote("reboot"), nil)
	if err == nil && a.code != 0 {
		return api.E(api.ErrInternal, "systemctl reboot: exit code "+strconv.Itoa(a.code)+" "+a.text())
	}
	return nil
}

// reports makes the reporter safe to call when its functions are nil.
type reports struct{ api.Reporter }

func (r reports) step(step, state string, percent int) {
	if r.Progress != nil {
		r.Progress(api.Progress{Step: step, State: state, Percent: percent})
	}
}

func (r reports) running(step string) { r.step(step, "running", -1) }

// end reports the result of a step and returns err again.
func (r reports) end(step string, err error) error {
	if err != nil {
		r.step(step, "failed", -1)
	} else {
		r.step(step, "done", 100)
	}
	return err
}

func (r reports) log(text string) {
	if r.Log == nil {
		return
	}
	for line := range strings.Lines(text) {
		if line = strings.TrimRight(line, "\r\n"); line != "" {
			r.Log(line)
		}
	}
}
