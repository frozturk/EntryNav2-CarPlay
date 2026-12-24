// Package fakeunit is a pretend EntryNav2 head unit for tests and demos: an SSH server that runs the
// received commands for real, in a temporary directory or in a container. It uses the real install.sh
// and uninstall.sh; only carplayd and a few system programs are replaced by small scripts.
package fakeunit

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/rand"
	"crypto/rsa"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"strconv"
	"strings"
	"sync"

	"golang.org/x/crypto/ssh"
)

// Firmware is what the pretend unit has in /etc/version.
const Firmware = "202402191339"

// Options describes a pretend unit.
type Options struct {
	Root     string // directory that plays the root file system; it must exist and be empty
	Password string
	// OldServer offers only what an SSH server of 2012 has.
	OldServer bool
	// KeyboardInteractive asks for the password with that method only.
	KeyboardInteractive bool
	// Command starts a shell command. nil runs it with sh in Root.
	Command func(command string) *exec.Cmd
}

// Unit is a running pretend unit.
type Unit struct {
	Root string
	Port int // on 127.0.0.1

	opts Options

	mu       sync.Mutex
	listener net.Listener
	signer   ssh.Signer
	conns    map[net.Conn]bool
	groups   map[int]bool // process groups of the commands; true: the command itself has ended
	commands []string
	wg       sync.WaitGroup
}

// Start prepares the files and listens on a free local port.
func Start(o Options) (*Unit, error) {
	u := &Unit{Root: o.Root, opts: o, conns: map[net.Conn]bool{}, groups: map[int]bool{}}
	if o.Command == nil {
		if o.Root == "" {
			return nil, errors.New("fakeunit: Root is empty")
		}
		for name, f := range Files() {
			p := filepath.Join(o.Root, name)
			if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
				return nil, err
			}
			if err := os.WriteFile(p, []byte(f.Text), f.Mode); err != nil {
				return nil, err
			}
		}
		for _, d := range Dirs() {
			if err := os.MkdirAll(filepath.Join(o.Root, d), 0o755); err != nil {
				return nil, err
			}
		}
	}
	if err := u.NewHostKey(); err != nil {
		return nil, err
	}
	if err := u.Listen(); err != nil {
		return nil, err
	}
	return u, nil
}

// File is a file of the pretend unit.
type File struct {
	Text string
	Mode fs.FileMode
}

// Dirs returns the empty directories of the pretend unit.
func Dirs() []string {
	return []string{
		"opt/hmi/data/ro/Plugins", "etc/systemd/system", "etc/udev/rules.d", "var/local/data", "tmp", "run",
	}
}

// Files returns the files of the pretend unit. The programs in fake/bin come first in PATH.
// Files in fake/ change their behaviour:
//
//	compat.txt, compat.rc  output and exit code of carplayd --compat
//	df.tmp, df.root        free KB
//	cp.fail                cp fails when its arguments contain this text
//	cp.slow                cp waits two seconds when its arguments contain this text
//	mount.fail             mount fails
//	mount.ro.fail          mount -o remount,ro fails, as it does while iDrive still maps a removed plugin
//	calls                  written: calls of mount, systemctl and udevadm
func Files() map[string]File {
	const head = "#!/bin/sh\nF=${CARPLAY_ROOT:-}/fake\n"
	return map[string]File{
		"etc/version":                    {Firmware + "\n", 0o644},
		"etc/udev/rules.d/99-ipod.rules": {"# BMW rule\n", 0o644},
		"fake/bin/uname": {head + `case "$1" in
-m) echo armv7l ;;
*) echo "Linux fake-entryevo 3.12.25-FR21.0 #1 SMP PREEMPT armv7l GNU/Linux" ;;
esac
`, 0o755},
		"fake/bin/df": {head + `for p in "$@"; do :; done
free=200000
case "$p" in
*/tmp) [ -f "$F/df.tmp" ] && free=$(cat "$F/df.tmp") ;;
*/) [ -f "$F/df.root" ] && free=$(cat "$F/df.root") ;;
esac
echo "Filesystem           1K-blocks      Used Available Use% Mounted on"
echo "/dev/disk/by-partlabel/a-long-name-that-busybox-wraps"
echo "                        500000    100000 $free  20% $p"
`, 0o755},
		"fake/bin/cp": {head + `if [ -f "$F/cp.slow" ]; then case "$*" in *"$(cat "$F/cp.slow")"*) sleep 2 ;; esac; fi
if [ -f "$F/cp.fail" ]; then case "$*" in *"$(cat "$F/cp.fail")"*)
    echo "cp: write error: No space left on device" >&2; exit 1 ;;
esac; fi
exec /bin/cp "$@"
`, 0o755},
		"fake/bin/mount": {head + `echo "mount $*" >> "$F/calls"
if [ -f "$F/mount.ro.fail" ]; then case "$*" in *remount,ro*) exit 1 ;; esac; fi
[ ! -f "$F/mount.fail" ]
`, 0o755},
		"fake/bin/systemctl": {head + `echo "systemctl $*" >> "$F/calls"
`, 0o755},
		"fake/bin/udevadm": {head + `echo "udevadm $*" >> "$F/calls"
`, 0o755},
	}
}

func daemon(version string) string {
	return `#!/bin/sh
# pretend carplayd ` + version + `
F=${CARPLAY_ROOT:-}/fake
case "$1" in
--version) echo "carplayd (EntryNav2-CarPlay) ` + version + `" ;;
--compat)
    if [ -f "$F/compat.txt" ]; then
        cat "$F/compat.txt"
    else
        echo "@ok|config|wired=1 wireless=1"
        echo "@info|bt_backend|alps"
        echo "@warn|killswitch|a detail with a | in it"
        echo "@ok|data_dir|/var/local/data/CarPlay writable"
    fi
    [ -f "$F/compat.rc" ] && exit "$(cat "$F/compat.rc")"
    exit 0 ;;
esac
`
}

// Package returns the files of a release with a pretend carplayd. deployDir is scripts/deploy of
// the repository.
func Package(deployDir, version string) (map[string][]byte, error) {
	const plugin = "install-root/opt/hmi/data/ro/Plugins/EntryCarPlay/"
	so := []byte("pretend plugin " + version + "\n")
	files := map[string][]byte{
		"install-root/opt/carplay/carplayd":               []byte(daemon(version)),
		"install-root/opt/carplay/THIRD_PARTY_NOTICES.md": []byte("notices " + version + "\n"),
		plugin + "EntryCarPlay":                           so,
		plugin + "libEntryCarPlay.so":                     so,
		plugin + "EntryCarPlay.manifest":                  []byte("manifest " + version + "\n"),
		plugin + "EntryCarPlay.xml":                       []byte("<xml>" + version + "</xml>\n"),
		plugin + "EntryCarPlay_ALL_Images.zip":            []byte("images " + version + "\n"),
	}
	for _, n := range []string{"install.sh", "uninstall.sh", "entry-carplay.service", "99-ipod_entrycarplay-usbcfg.rules"} {
		b, err := os.ReadFile(filepath.Join(deployDir, n))
		if err != nil {
			return nil, err
		}
		files["deploy/"+n] = b
	}
	return files, nil
}

// WriteArchive writes files as a release archive (.tar.gz).
func WriteArchive(file string, files map[string][]byte) error {
	var b bytes.Buffer
	gz := gzip.NewWriter(&b)
	tw := tar.NewWriter(gz)
	dirs := map[string]bool{".": true}
	var addDir func(d string) error
	addDir = func(d string) error {
		if dirs[d] {
			return nil
		}
		dirs[d] = true
		if err := addDir(path.Dir(d)); err != nil {
			return err
		}
		return tw.WriteHeader(&tar.Header{Name: d + "/", Typeflag: tar.TypeDir, Mode: 0o755})
	}
	for n, data := range files {
		if err := addDir(path.Dir(n)); err != nil {
			return err
		}
		mode := int64(0o644)
		if base := path.Base(n); base == "carplayd" || base == "EntryCarPlay" || strings.HasSuffix(base, ".so") {
			mode = 0o755
		}
		if err := tw.WriteHeader(&tar.Header{Name: n, Typeflag: tar.TypeReg, Mode: mode, Size: int64(len(data))}); err != nil {
			return err
		}
		if _, err := tw.Write(data); err != nil {
			return err
		}
	}
	if err := errors.Join(tw.Close(), gz.Close()); err != nil {
		return err
	}
	return os.WriteFile(file, b.Bytes(), 0o600)
}

// NewHostKey gives the unit another identity, as after a firmware update.
func (u *Unit) NewHostKey() error {
	k, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		return err
	}
	s, err := ssh.NewSignerFromKey(k)
	if err != nil {
		return err
	}
	if u.opts.OldServer {
		s, err = ssh.NewSignerWithAlgorithms(s.(ssh.AlgorithmSigner), []string{ssh.KeyAlgoRSA})
		if err != nil {
			return err
		}
	}
	u.mu.Lock()
	u.signer = s
	u.mu.Unlock()
	return nil
}

// Fingerprint returns the SHA256 fingerprint of the current host key.
func (u *Unit) Fingerprint() string {
	u.mu.Lock()
	defer u.mu.Unlock()
	return ssh.FingerprintSHA256(u.signer.PublicKey())
}

// Listen opens the SSH port, the same one as before after StopListening.
func (u *Unit) Listen() error {
	l, err := net.Listen("tcp4", net.JoinHostPort("127.0.0.1", strconv.Itoa(u.Port)))
	if err != nil {
		return err
	}
	u.mu.Lock()
	u.listener = l
	u.Port = l.Addr().(*net.TCPAddr).Port
	u.mu.Unlock()
	u.wg.Go(func() {
		for {
			c, err := l.Accept()
			if err != nil {
				return
			}
			u.mu.Lock()
			u.conns[c] = true
			u.mu.Unlock()
			u.wg.Go(func() {
				u.serve(c)
				c.Close()
				u.mu.Lock()
				delete(u.conns, c)
				u.mu.Unlock()
			})
		}
	})
	return nil
}

// StopListening closes the SSH port. Open connections stay.
func (u *Unit) StopListening() {
	u.mu.Lock()
	defer u.mu.Unlock()
	u.listener.Close()
}

// Drop breaks all connections and sends SIGHUP to everything that was started over them.
func (u *Unit) Drop() {
	u.mu.Lock()
	defer u.mu.Unlock()
	for c := range u.conns {
		c.Close()
	}
	for g := range u.groups {
		hangUp(g)
	}
}

// Close stops the unit.
func (u *Unit) Close() {
	u.StopListening()
	u.Drop()
	u.wg.Wait()
}

// Commands returns every command that was received.
func (u *Unit) Commands() []string {
	u.mu.Lock()
	defer u.mu.Unlock()
	return append([]string(nil), u.commands...)
}

func (u *Unit) config() *ssh.ServerConfig {
	good := func(p string) error {
		if subtle.ConstantTimeCompare([]byte(p), []byte(u.opts.Password)) == 1 {
			return nil
		}
		return errors.New("wrong password")
	}
	cfg := &ssh.ServerConfig{ServerVersion: "SSH-2.0-OpenSSH_6.0"}
	if u.opts.KeyboardInteractive {
		cfg.KeyboardInteractiveCallback = func(_ ssh.ConnMetadata, ask ssh.KeyboardInteractiveChallenge) (*ssh.Permissions, error) {
			a, err := ask("", "", []string{"Password: "}, []bool{false})
			if err != nil {
				return nil, err
			}
			return nil, good(a[0])
		}
	} else {
		cfg.PasswordCallback = func(m ssh.ConnMetadata, p []byte) (*ssh.Permissions, error) {
			if m.User() != "root" {
				return nil, errors.New("wrong user")
			}
			return nil, good(string(p))
		}
	}
	if u.opts.OldServer {
		cfg.KeyExchanges = []string{ssh.InsecureKeyExchangeDH1SHA1}
		cfg.Ciphers = []string{ssh.InsecureCipherAES128CBC, ssh.InsecureCipherTripleDESCBC}
		cfg.MACs = []string{ssh.HMACSHA1}
	}
	u.mu.Lock()
	cfg.AddHostKey(u.signer)
	u.mu.Unlock()
	return cfg
}

func (u *Unit) serve(c net.Conn) {
	conn, chans, reqs, err := ssh.NewServerConn(c, u.config())
	if err != nil {
		return
	}
	defer conn.Close()
	go ssh.DiscardRequests(reqs)
	var wg sync.WaitGroup
	defer wg.Wait()
	for n := range chans {
		if n.ChannelType() != "session" {
			n.Reject(ssh.UnknownChannelType, "")
			continue
		}
		ch, reqs, err := n.Accept()
		if err != nil {
			return
		}
		wg.Go(func() { u.session(ch, reqs) })
	}
}

func (u *Unit) session(ch ssh.Channel, reqs <-chan *ssh.Request) {
	defer ch.Close()
	for r := range reqs {
		if r.Type != "exec" || len(r.Payload) < 4 {
			r.Reply(false, nil)
			continue
		}
		r.Reply(true, nil)
		go ssh.DiscardRequests(reqs)
		code := u.run(string(r.Payload[4:]), ch)
		ch.SendRequest("exit-status", false, binary.BigEndian.AppendUint32(nil, uint32(code)))
		return
	}
}

func (u *Unit) run(command string, ch ssh.Channel) int {
	var cmd *exec.Cmd
	if u.opts.Command != nil {
		cmd = u.opts.Command(command)
	} else {
		cmd = exec.Command("sh", "-c", command)
		cmd.Dir = u.Root
		cmd.Env = []string{
			"CARPLAY_ROOT=" + u.Root,
			"PATH=" + filepath.Join(u.Root, "fake", "bin") + ":/usr/bin:/bin:/usr/sbin:/sbin",
			"HOME=/tmp",
			"COPYFILE_DISABLE=1", // macOS tar: no ._ files
		}
	}
	ownGroup(cmd)
	cmd.Stdout, cmd.Stderr = ch, ch.Stderr()
	// Not cmd.Stdin: Wait would then wait for the client to close its side.
	in, err := cmd.StdinPipe()
	if err != nil {
		return 127
	}
	if err := cmd.Start(); err != nil {
		fmt.Fprintln(ch.Stderr(), err)
		return 127
	}
	go func() {
		io.Copy(in, ch)
		in.Close()
	}()
	u.mu.Lock()
	u.commands = append(u.commands, command)
	u.groups[cmd.Process.Pid] = false
	u.mu.Unlock()
	err = cmd.Wait()
	u.mu.Lock()
	u.groups[cmd.Process.Pid] = true
	for g, ended := range u.groups { // remember only groups with a process that still runs in the background
		if ended && !groupAlive(g) {
			delete(u.groups, g)
		}
	}
	u.mu.Unlock()
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		if c := exit.ExitCode(); c >= 0 {
			return c
		}
		return 128
	}
	return 0
}
