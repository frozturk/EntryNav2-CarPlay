package unit

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/ssh"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const (
	dialTimeout      = 5 * time.Second
	handshakeTimeout = 30 * time.Second // old servers look up the client name first
	keepaliveEvery   = 5 * time.Second
	keepaliveTimeout = 10 * time.Second
)

// target is what is needed to connect again. The password stays in memory only.
type target struct {
	host     string
	port     int
	password string
}

// link is one SSH connection.
type link struct {
	client      *ssh.Client
	fingerprint string
	done        chan struct{} // closed when the connection is gone
	once        sync.Once
}

func (l *link) close() { l.once.Do(func() { l.client.Close() }) }

func (l *link) alive() bool {
	select {
	case <-l.done:
		return false
	default:
		return true
	}
}

// keepalive closes the connection when the unit stops answering, for example after the cable was
// pulled. Every waiting command then ends with an error.
func (l *link) keepalive() {
	t := time.NewTicker(keepaliveEvery)
	defer t.Stop()
	for {
		select {
		case <-l.done:
			return
		case <-t.C:
		}
		answer := make(chan error, 1)
		go func() {
			_, _, err := l.client.SendRequest("keepalive@openssh.com", true, nil)
			answer <- err
		}()
		select {
		case err := <-answer:
			if err == nil {
				continue
			}
		case <-time.After(keepaliveTimeout):
		case <-l.done:
		}
		l.close()
		return
	}
}

// tail keeps the last bytes of stderr.
type tail struct {
	mu sync.Mutex
	b  []byte
}

func (t *tail) Write(p []byte) (int, error) {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.b = append(t.b, p...)
	if n := len(t.b) - 16<<10; n > 0 {
		t.b = append([]byte(nil), t.b[n:]...)
	}
	return len(p), nil
}

func (t *tail) String() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	return strings.TrimSpace(string(t.b))
}

var errLost = errors.New("the connection to the head unit was lost")

// run executes a command. The error is errLost or a context error; an exit code is not an error.
func (l *link) run(ctx context.Context, cmd string, in io.Reader, out io.Writer) (code int, stderr string, err error) {
	if err := ctx.Err(); err != nil {
		return 0, "", err
	}
	type result struct {
		code int
		err  error
	}
	var errOut tail
	res := make(chan result, 1)
	stop := make(chan struct{})
	go func() {
		s, err := l.client.NewSession()
		if err != nil {
			res <- result{err: err}
			return
		}
		defer s.Close()
		ended := make(chan struct{})
		defer close(ended)
		go func() {
			select {
			case <-stop:
				s.Close()
			case <-ended:
			}
		}()
		s.Stdin, s.Stdout, s.Stderr = in, out, &errOut
		err = s.Run(cmd)
		var exit *ssh.ExitError
		if errors.As(err, &exit) {
			c := exit.ExitStatus()
			if c == 0 { // ended by a signal
				c = 128
			}
			res <- result{code: c}
			return
		}
		res <- result{err: err}
	}()
	select {
	case r := <-res:
		if r.err == nil {
			return r.code, errOut.String(), nil
		}
		if ctx.Err() != nil {
			return 0, errOut.String(), ctx.Err()
		}
		// No exit code: the connection broke or the server ended the session. Start fresh.
		l.close()
		return 0, errOut.String(), fmt.Errorf("%w: %v", errLost, r.err)
	case <-ctx.Done():
		close(stop)
		// Wait a moment so that nobody writes to out after the return.
		select {
		case <-res:
		case <-time.After(2 * time.Second):
			l.close()
			<-res
		}
		return 0, errOut.String(), ctx.Err()
	}
}

// legacyLast returns modern algorithms first and then the old ones for the unit's 2012-era server.
func legacyLast(f func(ssh.Algorithms) []string) []string {
	return append(f(ssh.SupportedAlgorithms()), f(ssh.InsecureAlgorithms())...)
}

// hostKeyAlgorithms puts the type of the pinned key first. Otherwise a server with several keys
// could show another one and look like a changed unit. DSA keys (ssh-dss) are not possible: the
// library does not support them any more.
func hostKeyAlgorithms(pinnedType string) []string {
	var first, rest []string
	for _, a := range legacyLast(func(x ssh.Algorithms) []string { return x.HostKeys }) {
		if strings.Contains(a, "-cert-") {
			continue
		}
		if a == pinnedType || pinnedType == ssh.KeyAlgoRSA && (a == ssh.KeyAlgoRSASHA256 || a == ssh.KeyAlgoRSASHA512) {
			first = append(first, a)
		} else {
			rest = append(rest, a)
		}
	}
	return append(first, rest...)
}

// dial opens a connection. The host key is stored only after the password was accepted.
func (c *Client) dial(ctx context.Context, t target, acceptNew bool) (*link, error) {
	conn, err := c.net.dialUnit(ctx, t.host, t.port)
	if err != nil {
		return nil, err
	}
	name := net.JoinHostPort(t.host, fmt.Sprint(t.port))
	pin, pinErr := c.pins.get(name)
	var offered ssh.PublicKey
	changed := false
	cfg := &ssh.ClientConfig{
		User: "root",
		Config: ssh.Config{
			KeyExchanges: legacyLast(func(a ssh.Algorithms) []string { return a.KeyExchanges }),
			Ciphers:      legacyLast(func(a ssh.Algorithms) []string { return a.Ciphers }),
			MACs:         legacyLast(func(a ssh.Algorithms) []string { return a.MACs }),
		},
		HostKeyAlgorithms: hostKeyAlgorithms(pin.Type),
		HostKeyCallback: func(_ string, _ net.Addr, key ssh.PublicKey) error {
			offered = key
			if pinErr == nil && (pin.Key == "" || pin.matches(key)) {
				return nil
			}
			// The user accepts the key that was shown, not another one that comes later.
			if acceptNew && c.pins.mayAccept(name, key) {
				return nil
			}
			changed = true
			c.pins.showed(name, key)
			return errors.New("host key changed")
		},
		Auth: []ssh.AuthMethod{
			ssh.Password(t.password),
			ssh.KeyboardInteractive(func(_, _ string, questions []string, echos []bool) ([]string, error) {
				answers := make([]string, len(questions))
				for i := range questions {
					if !echos[i] {
						answers[i] = t.password
					}
				}
				return answers, nil
			}),
		},
	}

	hctx, cancel := context.WithTimeout(ctx, handshakeTimeout)
	defer cancel()
	unhook := context.AfterFunc(hctx, func() { conn.Close() })
	sc, chans, reqs, err := ssh.NewClientConn(conn, name, cfg)
	stopped := unhook()
	if err == nil && !stopped {
		sc.Close()
		err = hctx.Err()
	}
	if err != nil {
		conn.Close()
		switch {
		case ctx.Err() != nil:
			return nil, ctx.Err()
		case changed:
			return nil, api.E(api.ErrHostKeyChanged, ssh.FingerprintSHA256(offered))
		case strings.Contains(err.Error(), "unable to authenticate"):
			return nil, api.E(api.ErrAuthFailed, "")
		case strings.Contains(err.Error(), "no common algorithm"):
			return nil, api.E(api.ErrInternal, err.Error())
		}
		return nil, api.E(api.ErrUnitNotFound, "no SSH answer: "+err.Error())
	}
	if err := c.pins.put(name, offered); err != nil {
		sc.Close()
		return nil, api.E(api.ErrInternal, "cannot store the host key: "+err.Error())
	}
	l := &link{
		client:      ssh.NewClient(sc, chans, reqs),
		fingerprint: ssh.FingerprintSHA256(offered),
		done:        make(chan struct{}),
	}
	go func() {
		l.client.Wait()
		close(l.done)
	}()
	go l.keepalive()
	return l, nil
}
