//go:build !windows

package unit

import (
	"context"
	"net"
	"net/netip"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"golang.org/x/crypto/ssh"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit/fakeunit"
)

func TestConnectInfo(t *testing.T) {
	t.Parallel()
	for name, o := range map[string]fakeunit.Options{
		"modern":               {},
		"old server":           {OldServer: true},
		"keyboard interactive": {KeyboardInteractive: true},
	} {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			u := startFake(t, o)
			c := testClient(t)
			i, err := c.Connect(t.Context(), request(u))
			if err != nil {
				t.Fatal(err)
			}
			want := api.UnitInfo{Host: "127.0.0.1", Fingerprint: u.Fingerprint(), Firmware: fakeunit.Firmware}
			if i != want {
				t.Fatalf("got %+v, want %+v", i, want)
			}
			// The connection must carry more than a few packets with the old ciphers too.
			if _, err := c.CheckCompat(t.Context(), pack(t, "1.0.0", nil), api.Reporter{}); err != nil {
				t.Fatal(err)
			}
		})
	}
}

func TestConnectErrors(t *testing.T) {
	t.Parallel()
	u := startFake(t, fakeunit.Options{})
	c := testClient(t)

	for _, r := range []api.ConnectRequest{
		{Host: ""}, {Host: "a b"}, {Host: "$(reboot)"}, {Host: "-oProxyCommand=x"}, {Host: "169.254.1"},
		{Host: "::1"}, {Host: "127.0.0.1", Port: 70000}, {Host: "127.0.0.1", Port: -1},
	} {
		_, err := c.Connect(t.Context(), r)
		wantCode(t, err, api.ErrInvalidInput)
	}

	r := request(u)
	r.Password = "wrong"
	_, err := c.Connect(t.Context(), r)
	wantCode(t, err, api.ErrAuthFailed)
	if _, err := os.Stat(filepath.Join(c.dataDir, "known_hosts.json")); err == nil {
		t.Fatal("the host key was stored before the login worked")
	}
	_, err = c.Info(t.Context())
	wantCode(t, err, api.ErrNotConnected)

	// Port 1 on loopback is closed, avoiding races with parallel tests reusing ephemeral ports.
	closedReq := request(u)
	closedReq.Port = 1
	_, err = c.Connect(t.Context(), closedReq)
	wantCode(t, err, api.ErrSSHClosed)

	// Something that accepts the connection and says nothing: cancel works.
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	ctx, cancel := context.WithTimeout(t.Context(), 300*time.Millisecond)
	defer cancel()
	start := time.Now()
	_, err = c.Connect(ctx, api.ConnectRequest{Host: "127.0.0.1", Port: l.Addr().(*net.TCPAddr).Port})
	if err == nil || time.Since(start) > 5*time.Second {
		t.Fatalf("cancel: %v after %v", err, time.Since(start))
	}
}

func TestLinkLocalErrors(t *testing.T) {
	t.Parallel()
	refused := &net.OpError{Op: "dial", Err: os.NewSyscallError("connect", errRefused)}
	eth := localIface{index: 1, name: "eth", addr: netip.MustParseAddr("169.254.7.7")}
	for name, c := range map[string]struct {
		ifs  []localIface
		err  error
		want string
	}{
		"no cable": {nil, context.DeadlineExceeded, api.ErrNoCable},
		"timeout":  {[]localIface{eth}, context.DeadlineExceeded, api.ErrUnitNotFound},
		"refused":  {[]localIface{eth, eth}, refused, api.ErrSSHClosed},
	} {
		t.Run(name, func(t *testing.T) {
			cl := testClient(t)
			cl.net = network{
				ifaces: func() ([]localIface, error) { return c.ifs, nil },
				dial: func(_ context.Context, via *localIface, _ string, _ int) (net.Conn, error) {
					if (via == nil) != (len(c.ifs) == 0) {
						t.Error("wrong interface")
					}
					return nil, c.err
				},
			}
			_, err := cl.Connect(t.Context(), api.ConnectRequest{Host: "169.254.1.0"})
			wantCode(t, err, c.want)
		})
	}
}

func TestHostKeyChanged(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	store := filepath.Join(c.dataDir, "known_hosts.json")
	i, err := os.Stat(store)
	if err != nil || i.Mode().Perm() != 0o600 {
		t.Fatalf("%v %v", i, err)
	}
	restart := func() {
		c.Close()
		u.StopListening()
		if err := u.NewHostKey(); err != nil {
			t.Fatal(err)
		}
		if err := u.Listen(); err != nil {
			t.Fatal(err)
		}
	}
	restart()
	_, err = c.Connect(t.Context(), request(u))
	wantCode(t, err, api.ErrHostKeyChanged)
	if !strings.Contains(err.Error(), u.Fingerprint()) {
		t.Fatalf("no fingerprint in %v", err)
	}

	accept := request(u)
	accept.AcceptNewHostKey = true

	// Another key than the one that was shown is not accepted.
	restart()
	_, err = c.Connect(t.Context(), accept)
	wantCode(t, err, api.ErrHostKeyChanged)

	// Accepting does not store the key when the password is wrong.
	bad := accept
	bad.Password = "wrong"
	_, err = c.Connect(t.Context(), bad)
	wantCode(t, err, api.ErrAuthFailed)
	_, err = c.Connect(t.Context(), request(u))
	wantCode(t, err, api.ErrHostKeyChanged)

	if _, err = c.Connect(t.Context(), accept); err != nil {
		t.Fatal(err)
	}
	if _, err = c.Connect(t.Context(), request(u)); err != nil {
		t.Fatal(err)
	}

	// A damaged file does not switch the protection off.
	if err := os.WriteFile(store, []byte("{"), 0o600); err != nil {
		t.Fatal(err)
	}
	_, err = c.Connect(t.Context(), request(u))
	wantCode(t, err, api.ErrHostKeyChanged)
	if _, err = c.Connect(t.Context(), accept); err != nil {
		t.Fatal(err)
	}
}

func TestPasswordIsNeverStoredOrSent(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	rec := &recorder{}
	if _, err := c.Install(t.Context(), pack(t, "1.0.0", nil), "1.0.0", rec.reporter()); err != nil {
		t.Fatal(err)
	}
	if err := c.SaveLogs(t.Context(), filepath.Join(c.dataDir, "x.zip"), "1", rec.reporter()); err != nil {
		t.Fatal(err)
	}
	filepath.WalkDir(c.dataDir, func(p string, d os.DirEntry, _ error) error {
		if b, err := os.ReadFile(p); err == nil && strings.Contains(string(b), testPass) {
			t.Errorf("password in %s", p)
		}
		return nil
	})
	if strings.Contains(rec.log(), testPass) {
		t.Error("password in the log")
	}
	for _, cmd := range u.Commands() {
		if strings.Contains(cmd, testPass) || strings.Contains(cmd, "127.0.0.1") {
			t.Error("user input in a command")
		}
	}
}

func TestReconnectAfterDrop(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	c.mu.Lock()
	l := c.link
	c.mu.Unlock()
	u.Drop()
	<-l.done
	if _, err := c.Info(t.Context()); err != nil {
		t.Fatal(err)
	}
	c.mu.Lock()
	l = c.link
	c.mu.Unlock()
	u.StopListening()
	u.Drop()
	<-l.done
	_, err := c.Info(t.Context())
	wantCode(t, err, api.ErrConnectionLost)
}

func TestNotEntryNav2(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	put(t, u, "fake/bin/uname", "#!/bin/sh\necho x86_64\n")
	before := snapshot(t, u)
	file := pack(t, "1.0.0", nil)
	if _, err := c.Info(t.Context()); err != nil {
		t.Fatal(err)
	}
	_, err := c.Install(t.Context(), file, "1.0.0", api.Reporter{})
	wantCode(t, err, api.ErrNotEntryNav2)
	_, err = c.CheckCompat(t.Context(), file, api.Reporter{})
	wantCode(t, err, api.ErrNotEntryNav2)
	_, err = c.Uninstall(t.Context(), true, api.Reporter{})
	wantCode(t, err, api.ErrNotEntryNav2)
	wantCode(t, c.Restart(t.Context()), api.ErrNotEntryNav2)
	sameSnapshot(t, before, snapshot(t, u))
	if has(u, "tmp/carplay-stage") || has(u, "fake/calls") {
		t.Error("something ran on the wrong machine")
	}
}

func TestRestart(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	if err := c.Restart(t.Context()); err != nil {
		t.Fatal(err)
	}
	if got := get(t, u, "fake/calls"); got != "systemctl reboot\n" {
		t.Fatalf("%q", got)
	}
	// The unit takes the connection away while it restarts.
	put(t, u, "fake/bin/systemctl", "#!/bin/sh\nkill -HUP $PPID\nsleep 5\n")
	time.AfterFunc(700*time.Millisecond, u.Drop)
	if err := c.Restart(t.Context()); err != nil {
		t.Fatal(err)
	}
}

func TestConcurrentUse(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	file := pack(t, "1.0.0", nil)
	var wg sync.WaitGroup
	for range 4 {
		wg.Go(func() {
			if _, err := c.Info(background()); err != nil {
				t.Error(err)
			}
		})
		wg.Go(func() {
			if _, err := c.CheckCompat(background(), file, api.Reporter{}); err != nil && code(err) != api.ErrJobRunning {
				t.Error(err)
			}
		})
		wg.Go(func() { u.Commands() })
	}
	wg.Wait()
}

func TestAlgorithms(t *testing.T) {
	a := hostKeyAlgorithms("ssh-rsa")
	if a[0] != ssh.KeyAlgoRSASHA256 || a[1] != ssh.KeyAlgoRSASHA512 || a[2] != ssh.KeyAlgoRSA {
		t.Errorf("pinned type is not first: %v", a)
	}
	a = hostKeyAlgorithms("")
	if a[len(a)-1] != ssh.KeyAlgoRSA {
		t.Errorf("SHA-1 is not last: %v", a)
	}
}

func TestEmbeddedUninstallerIsCurrent(t *testing.T) {
	b, err := os.ReadFile(filepath.Join(deployDir, "uninstall.sh"))
	if err != nil {
		t.Fatal(err)
	}
	if string(b) != uninstallScript {
		t.Fatal("copy scripts/deploy/uninstall.sh to internal/unit/scripts/uninstall.sh")
	}
}

func TestScriptsUseOnlyKnownTools(t *testing.T) {
	for _, n := range []string{"info", "space", "upload", "unpack", "stage_uninstaller", "compat", "version", "dryrun",
		"backup", "backup_get", "launch", "poll", "logfile", "sysinfo", "reboot", "job"} {
		s := remote(n)
		if out, err := exec.Command("sh", "-n", "-c", s).CombinedOutput(); err != nil {
			t.Errorf("%s: %s", n, out)
		}
		for line := range strings.Lines(s) {
			if strings.HasPrefix(strings.TrimSpace(line), "#") {
				continue
			}
			for _, w := range strings.Fields(line) {
				switch w {
				case "head", "tail", "nohup", "setsid", "timeout", "readlink", "local", "[[":
					t.Errorf("%s uses %s", n, w)
				}
			}
		}
	}
}
