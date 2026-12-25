package unit

import (
	"bufio"
	"context"
	"net/netip"
	"os"
	"os/exec"
	"regexp"
	"runtime"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const (
	discoverLimit = 6 * time.Second
	// Windows needs about two seconds to report a refused connection, because it tries again.
	knownTimeout   = 2300 * time.Millisecond
	scanDelay      = time.Second
	scanTimeout    = 400 * time.Millisecond
	scanParallel   = 128
	arpTimeout     = 1500 * time.Millisecond
	maxNeighbours  = 64
	maxInterfaces  = 6
	discoverSSH    = 22
	settleAfterHit = 150 * time.Millisecond
)

// Addresses seen on EntryNav2 units, most common first.
var knownHosts = []netip.Addr{
	netip.MustParseAddr("169.254.1.0"),
	netip.MustParseAddr("169.254.199.99"),
	netip.MustParseAddr("169.254.199.98"),
}

var scanNets = []netip.Prefix{
	netip.MustParsePrefix("169.254.1.0/24"),
	netip.MustParsePrefix("169.254.199.0/24"),
}

// Discover looks for the head unit on the link-local interfaces. It never contacts other networks.
func Discover(ctx context.Context) (api.Discovery, error) {
	return systemNetwork().discover(ctx)
}

type search struct {
	n   network
	ifs []localIface

	mu    sync.Mutex
	asked map[netip.Addr]bool
	found map[netip.Addr]api.Found
	hit   chan struct{} // closed at the first host with an open port
	once  sync.Once
}

func (n network) discover(parent context.Context) (api.Discovery, error) {
	out := api.Discovery{Hosts: []api.Found{}}
	ifs, err := n.ifaces()
	if err != nil {
		return out, api.E(api.ErrInternal, err.Error())
	}
	if len(ifs) == 0 {
		return out, parent.Err()
	}
	out.HasLinkLocal = true
	if len(ifs) > maxInterfaces {
		ifs = ifs[:maxInterfaces]
	}
	ctx, cancel := context.WithTimeout(parent, discoverLimit)
	defer cancel()
	s := &search{n: n, ifs: ifs, asked: map[netip.Addr]bool{}, found: map[netip.Addr]api.Found{}, hit: make(chan struct{})}
	for _, i := range ifs {
		s.asked[i.addr] = true // this computer
	}

	var wg sync.WaitGroup
	wg.Go(func() { s.probeAll(ctx, knownHosts, knownTimeout) })
	wg.Go(func() { s.probeAll(ctx, s.neighbours(ctx), knownTimeout) })
	wg.Go(func() {
		select {
		case <-s.hit:
			return
		case <-ctx.Done():
			return
		case <-time.After(scanDelay):
		}
		var hosts []netip.Addr
		for _, p := range scanNets {
			for a := p.Addr(); p.Contains(a); a = a.Next() {
				hosts = append(hosts, a)
			}
		}
		s.probeAll(ctx, hosts, scanTimeout)
		// The scan filled the ARP table: hosts that are there but slow to answer are in it now.
		select {
		case <-s.hit:
		default:
			s.mu.Lock()
			for _, p := range scanNets { // ask again, with more time
				for a := range s.asked {
					if _, ok := s.found[a]; p.Contains(a) && !ok && !slices.Contains(knownHosts, a) {
						delete(s.asked, a)
					}
				}
			}
			for _, i := range s.ifs {
				s.asked[i.addr] = true
			}
			s.mu.Unlock()
			s.probeAll(ctx, s.neighbours(ctx), knownTimeout)
		}
	})
	all := make(chan struct{})
	go func() { wg.Wait(); close(all) }()
	select {
	case <-all:
	case <-s.hit:
		// One open unit is enough. Give others that answer at the same time a chance.
		select {
		case <-all:
		case <-time.After(settleAfterHit):
		}
	}
	cancel()
	<-all
	if parent.Err() != nil {
		return out, parent.Err()
	}
	out.Hosts = s.sorted()
	return out, nil
}

func (s *search) neighbours(ctx context.Context) []netip.Addr {
	actx, cancel := context.WithTimeout(ctx, arpTimeout)
	defer cancel()
	var out []netip.Addr
	for _, a := range s.n.neighbours(actx) {
		if linkLocal.Contains(a) && len(out) < maxNeighbours {
			out = append(out, a)
		}
	}
	return out
}

// probeAll asks every new address on every interface and returns when all are done.
func (s *search) probeAll(ctx context.Context, hosts []netip.Addr, timeout time.Duration) {
	slots := make(chan struct{}, scanParallel)
	var wg sync.WaitGroup
	for _, h := range hosts {
		s.mu.Lock()
		skip := s.asked[h]
		s.asked[h] = true
		s.mu.Unlock()
		if skip {
			continue
		}
		for i := range s.ifs {
			select {
			case slots <- struct{}{}:
			case <-ctx.Done():
				wg.Wait()
				return
			}
			wg.Go(func() {
				defer func() { <-slots }()
				answers, open := s.n.probe(ctx, &s.ifs[i], h, discoverSSH, timeout)
				if !answers {
					return
				}
				s.mu.Lock()
				f := s.found[h]
				s.found[h] = api.Found{Host: h.String(), SSHOpen: f.SSHOpen || open}
				s.mu.Unlock()
				if open {
					s.once.Do(func() { close(s.hit) })
				}
			})
		}
	}
	wg.Wait()
}

// sorted returns open hosts first, then the usual addresses, then the rest by number.
func (s *search) sorted() []api.Found {
	s.mu.Lock()
	defer s.mu.Unlock()
	rank := func(a netip.Addr) int {
		r := slices.Index(knownHosts, a)
		if r < 0 {
			r = len(knownHosts)
		}
		if !s.found[a].SSHOpen {
			r += 100
		}
		return r
	}
	addrs := make([]netip.Addr, 0, len(s.found))
	for a := range s.found {
		addrs = append(addrs, a)
	}
	slices.SortFunc(addrs, func(a, b netip.Addr) int {
		if d := rank(a) - rank(b); d != 0 {
			return d
		}
		return a.Compare(b)
	})
	out := make([]api.Found, len(addrs))
	for i, a := range addrs {
		out[i] = s.found[a]
	}
	return out
}

func arpNeighbours(ctx context.Context) []netip.Addr {
	if runtime.GOOS == "linux" {
		b, err := os.ReadFile("/proc/net/arp")
		if err != nil {
			return nil
		}
		return parseARP(string(b))
	}
	args := []string{"-a"}
	if runtime.GOOS != "windows" {
		args = []string{"-an"} // no name lookups
	}
	cmd := exec.CommandContext(ctx, "arp", args...)
	hideWindow(cmd)
	b, err := cmd.Output()
	if err != nil {
		return nil
	}
	return parseARP(string(b))
}

var (
	reARPAddr = regexp.MustCompile(`\b169\.254\.\d{1,3}\.\d{1,3}\b`)
	reMAC     = regexp.MustCompile(`(?i)\b[0-9a-f]{1,2}(?:[:-][0-9a-f]{1,2}){5}\b`)
)

// parseARP reads "arp -a" of macOS and Windows and /proc/net/arp of Linux: a line with a link-local
// address and a usable hardware address is a neighbour.
func parseARP(text string) []netip.Addr {
	var out []netip.Addr
	sc := bufio.NewScanner(strings.NewReader(text))
	for sc.Scan() {
		mac := reMAC.FindString(sc.Text())
		a, err := netip.ParseAddr(reARPAddr.FindString(sc.Text()))
		if err != nil || mac == "" || strings.Trim(mac, "0:-") == "" || strings.Trim(strings.ToLower(mac), "f:-") == "" {
			continue
		}
		if !slices.Contains(out, a) {
			out = append(out, a)
		}
	}
	return out
}
