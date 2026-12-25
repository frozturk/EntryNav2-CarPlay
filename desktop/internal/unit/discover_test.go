package unit

import (
	"context"
	"net"
	"net/netip"
	"os"
	"reflect"
	"runtime"
	"sync"
	"testing"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

func addrs(s ...string) []netip.Addr {
	var out []netip.Addr
	for _, a := range s {
		out = append(out, netip.MustParseAddr(a))
	}
	return out
}

func TestParseARP(t *testing.T) {
	for name, c := range map[string]struct {
		text string
		want []netip.Addr
	}{
		"macOS": {`? (169.254.1.0) at 0:1a:37:5:6:7 on en5 [ethernet]
? (169.254.20.20) at (incomplete) on en5 [ethernet]
? (169.254.255.255) at ff:ff:ff:ff:ff:ff on en5 [ethernet]
? (192.168.1.1) at 0:1a:37:5:6:8 on en0 ifscope [ethernet]
`, addrs("169.254.1.0")},
		"Windows": {"\r\nInterface: 169.254.31.7 --- 0xb\r\n  Internet Address      Physical Address      Type\r\n" +
			"  169.254.199.99        00-1a-37-05-06-07     dynamic\r\n  169.254.255.255       ff-ff-ff-ff-ff-ff     static\r\n" +
			"  224.0.0.22            01-00-5e-00-00-16     static\r\n", addrs("169.254.199.99")},
		"Linux": {`IP address       HW type     Flags       HW address            Mask     Device
169.254.1.0      0x1         0x2         00:1a:37:05:06:07     *        eth0
169.254.1.9      0x1         0x0         00:00:00:00:00:00     *        eth0
`, addrs("169.254.1.0")},
	} {
		if got := parseARP(c.text); !reflect.DeepEqual(got, c.want) {
			t.Errorf("%s: %v", name, got)
		}
	}
}

// fakeNet answers for a few addresses and records what was asked.
type fakeNet struct {
	open, refused []netip.Addr
	arp           func(call int) []netip.Addr
	slow          map[string]time.Duration

	mu    sync.Mutex
	calls int
	asked map[string]int
	most  int
	now   int
}

func (f *fakeNet) network(ifs ...string) network {
	f.asked = map[string]int{}
	var li []localIface
	for i, a := range ifs {
		li = append(li, localIface{index: i + 1, name: "eth", addr: netip.MustParseAddr(a)})
	}
	return network{
		ifaces: func() ([]localIface, error) { return li, nil },
		neighbours: func(context.Context) []netip.Addr {
			f.mu.Lock()
			defer f.mu.Unlock()
			f.calls++
			if f.arp == nil {
				return nil
			}
			return f.arp(f.calls)
		},
		dial: func(ctx context.Context, via *localIface, host string, _ int) (net.Conn, error) {
			f.mu.Lock()
			f.asked[host]++
			f.now++
			f.most = max(f.most, f.now)
			f.mu.Unlock()
			defer func() { f.mu.Lock(); f.now--; f.mu.Unlock() }()
			if d := f.slow[host]; d > 0 {
				select {
				case <-time.After(d):
				case <-ctx.Done():
					return nil, ctx.Err()
				}
			}
			for _, a := range f.open {
				if a.String() == host {
					c, _ := net.Pipe()
					return c, nil
				}
			}
			for _, a := range f.refused {
				if a.String() == host {
					return nil, &net.OpError{Op: "dial", Err: os.NewSyscallError("connect", errRefused)}
				}
			}
			<-ctx.Done()
			return nil, ctx.Err()
		},
	}
}

func TestDiscover(t *testing.T) {
	t.Parallel()
	for name, c := range map[string]struct {
		f    *fakeNet
		ifs  []string
		want []api.Found
		max  time.Duration
	}{
		"no cable": {&fakeNet{}, nil, []api.Found{}, time.Second},
		"nothing":  {&fakeNet{}, []string{"169.254.7.7"}, []api.Found{}, 7 * time.Second},
		"usual address": {&fakeNet{open: addrs("169.254.1.0")}, []string{"169.254.7.7"},
			[]api.Found{{Host: "169.254.1.0", SSHOpen: true}}, time.Second},
		"best first": {&fakeNet{open: addrs("169.254.199.98", "169.254.1.0"), refused: addrs("169.254.3.3"),
			arp: func(int) []netip.Addr { return addrs("169.254.3.3", "192.168.1.1") }}, []string{"169.254.7.7"},
			[]api.Found{{Host: "169.254.1.0", SSHOpen: true}, {Host: "169.254.199.98", SSHOpen: true}, {Host: "169.254.3.3"}}, time.Second},
		"SSH closed": {&fakeNet{refused: addrs("169.254.1.0")}, []string{"169.254.7.7"},
			[]api.Found{{Host: "169.254.1.0"}}, 7 * time.Second},
		"scan": {&fakeNet{open: addrs("169.254.199.7")}, []string{"169.254.1.1", "169.254.7.8"},
			[]api.Found{{Host: "169.254.199.7", SSHOpen: true}}, 6 * time.Second},
		"slow host in the scan": {&fakeNet{refused: addrs("169.254.1.44"), slow: map[string]time.Duration{"169.254.1.44": time.Second},
			arp: func(call int) []netip.Addr {
				if call == 1 {
					return nil
				}
				return addrs("169.254.1.44")
			}}, []string{"169.254.7.7"}, []api.Found{{Host: "169.254.1.44"}}, 7 * time.Second},
	} {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			start := time.Now()
			d, err := c.f.network(c.ifs...).discover(t.Context())
			if err != nil {
				t.Fatal(err)
			}
			if took := time.Since(start); took > c.max {
				t.Errorf("took %v", took)
			}
			if d.HasLinkLocal != (len(c.ifs) > 0) || !reflect.DeepEqual(d.Hosts, c.want) {
				t.Errorf("got %+v", d)
			}
			c.f.mu.Lock()
			defer c.f.mu.Unlock()
			for h := range c.f.asked {
				if !linkLocal.Contains(netip.MustParseAddr(h)) {
					t.Errorf("asked %s", h)
				}
				for _, own := range c.ifs {
					if h == own {
						t.Errorf("asked this computer")
					}
				}
			}
			if c.f.most > scanParallel+2*maxInterfaces*maxNeighbours {
				t.Errorf("%d connections at once", c.f.most)
			}
		})
	}
	t.Run("cancel", func(t *testing.T) {
		t.Parallel()
		ctx, cancel := context.WithTimeout(t.Context(), 200*time.Millisecond)
		defer cancel()
		start := time.Now()
		_, err := (&fakeNet{}).network("169.254.7.7").discover(ctx)
		if err == nil || time.Since(start) > 2*time.Second {
			t.Errorf("%v after %v", err, time.Since(start))
		}
	})
}

// The real dial code, on the loopback interface only.
func TestProbeLoopback(t *testing.T) {
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	port := l.Addr().(*net.TCPAddr).Port
	lo := &localIface{addr: netip.MustParseAddr("127.0.0.1")}
	ifs, _ := net.Interfaces()
	for _, i := range ifs {
		if i.Flags&net.FlagLoopback != 0 {
			lo.index, lo.name = i.Index, i.Name
		}
	}
	n := systemNetwork()
	if a, o := n.probe(t.Context(), lo, lo.addr, port, 3*time.Second); !a || !o {
		t.Error("open port not seen")
	}
	l.Close()
	if a, o := n.probe(t.Context(), lo, lo.addr, port, 3*time.Second); !a || o {
		t.Error("refused port not seen")
	}
	if runtime.GOOS == "darwin" { // proves that the interface is really used
		if en := otherInterface(ifs); en != nil {
			_, err := dialVia(t.Context(), &localIface{index: en.Index, name: en.Name, addr: lo.addr}, "127.0.0.1", port)
			if err == nil || isRefused(err) {
				t.Errorf("the connection did not stay on %s: %v", en.Name, err)
			}
		}
	}
}

func otherInterface(ifs []net.Interface) *net.Interface {
	for i := range ifs {
		if ifs[i].Flags&net.FlagLoopback == 0 && ifs[i].Flags&net.FlagUp != 0 && len(ifs[i].HardwareAddr) == 6 {
			return &ifs[i]
		}
	}
	return nil
}
