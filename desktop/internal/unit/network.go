package unit

import (
	"context"
	"errors"
	"net"
	"net/netip"
	"strconv"
	"syscall"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

var linkLocal = netip.MustParsePrefix("169.254.0.0/16")

// localIface is a network interface of this computer with a link-local address.
type localIface struct {
	index int
	name  string
	addr  netip.Addr
}

// network is the access to the computer's network. Tests replace the functions.
type network struct {
	ifaces     func() ([]localIface, error)
	dial       func(ctx context.Context, via *localIface, host string, port int) (net.Conn, error)
	neighbours func(ctx context.Context) []netip.Addr
}

func systemNetwork() network {
	return network{ifaces: linkLocalIfaces, dial: dialVia, neighbours: arpNeighbours}
}

func linkLocalIfaces() ([]localIface, error) {
	all, err := net.Interfaces()
	if err != nil {
		return nil, err
	}
	var out []localIface
	for _, i := range all {
		if i.Flags&net.FlagUp == 0 || i.Flags&net.FlagLoopback != 0 {
			continue
		}
		addrs, err := i.Addrs()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			p, err := netip.ParsePrefix(a.String())
			if err == nil && linkLocal.Contains(p.Addr()) {
				out = append(out, localIface{index: i.Index, name: i.Name, addr: p.Addr()})
				break
			}
		}
	}
	return out, nil
}

// dialVia connects through one interface. With several interfaces the system can send link-local
// addresses to the Wi-Fi, so both the local address and the interface are fixed.
func dialVia(ctx context.Context, via *localIface, host string, port int) (net.Conn, error) {
	d := net.Dialer{}
	if via != nil {
		d.LocalAddr = &net.TCPAddr{IP: via.addr.AsSlice()}
		d.Control = func(_, _ string, rc syscall.RawConn) error {
			// Not allowed everywhere (Linux needs a recent kernel). The local address still helps.
			_ = rc.Control(func(fd uintptr) { bindToInterface(fd, via) })
			return nil
		}
	}
	return d.DialContext(ctx, "tcp4", net.JoinHostPort(host, strconv.Itoa(port)))
}

// dialUnit opens a TCP connection and says why it did not work.
func (n network) dialUnit(ctx context.Context, host string, port int) (net.Conn, error) {
	dctx, cancel := context.WithTimeout(ctx, dialTimeout)
	defer cancel()
	vias := []*localIface{nil}
	noCable := false
	if a, err := netip.ParseAddr(host); err == nil && linkLocal.Contains(a) {
		ifs, err := n.ifaces()
		noCable = err == nil && len(ifs) == 0
		if len(ifs) > 0 {
			vias = nil
			for i := range ifs {
				vias = append(vias, &ifs[i])
			}
		}
	}
	type result struct {
		conn net.Conn
		err  error
	}
	res := make(chan result, len(vias))
	for _, v := range vias {
		go func() {
			c, err := n.dial(dctx, v, host, port)
			res <- result{c, err}
		}()
	}
	refused := false
	var last error
	for i := range vias {
		r := <-res
		if r.err == nil {
			cancel()
			rest := len(vias) - i - 1
			go func() {
				for range rest {
					if x := <-res; x.conn != nil {
						x.conn.Close()
					}
				}
			}()
			return r.conn, nil
		}
		refused = refused || isRefused(r.err)
		last = r.err
	}
	switch {
	case ctx.Err() != nil:
		return nil, ctx.Err()
	case refused:
		return nil, api.E(api.ErrSSHClosed, "")
	case noCable:
		return nil, api.E(api.ErrNoCable, "")
	}
	return nil, api.E(api.ErrUnitNotFound, last.Error())
}

func isRefused(err error) bool {
	return errors.Is(err, syscall.ECONNREFUSED) || errors.Is(err, errRefused)
}

// probe returns whether something answers at the address, and whether the port is open.
func (n network) probe(ctx context.Context, via *localIface, a netip.Addr, port int, timeout time.Duration) (answers, open bool) {
	pctx, cancel := context.WithTimeout(ctx, timeout)
	defer cancel()
	c, err := n.dial(pctx, via, a.String(), port)
	if err == nil {
		c.Close()
		return true, true
	}
	return isRefused(err), false
}
