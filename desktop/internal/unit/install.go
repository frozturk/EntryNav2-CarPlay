package unit

import (
	"archive/tar"
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const (
	stagedDaemon = `"$STAGE/install-root/$OPT_REL/carplayd"`
	spareKB      = 2048 // free space that must stay on /tmp
	spareRootKB  = 1024
	dataKB       = 1024
)

// begin starts an operation that needs the unit for itself.
func (c *Client) begin(ctx context.Context) (state map[string]string, done func(), err error) {
	if !c.op.TryLock() {
		return nil, nil, api.E(api.ErrJobRunning, "")
	}
	state, err = c.ready(ctx)
	if err != nil {
		c.op.Unlock()
		return nil, nil, err
	}
	return state, c.op.Unlock, nil
}

// failed turns an unexpected result into an error with the unit's own words.
func failed(what string, a answer) error {
	if noSpace(a.text()) {
		return api.E(api.ErrNoSpace, what)
	}
	return api.E(api.ErrInternal, fmt.Sprintf("%s: exit code %d: %s", what, a.code, lastLines(a.text(), 10)))
}

func noSpace(s string) bool { return strings.Contains(strings.ToLower(s), "no space left") }

func lastLines(s string, n int) string {
	l := strings.Split(strings.TrimSpace(s), "\n")
	if len(l) > n {
		l = l[len(l)-n:]
	}
	return strings.Join(l, "\n")
}

// CheckCompat uploads the package to /tmp and runs its compatibility check.
func (c *Client) CheckCompat(ctx context.Context, archivePath string, rep api.Reporter) (api.CompatReport, error) {
	r := reports{rep}
	a, err := readArchive(archivePath)
	if err != nil {
		return api.CompatReport{}, api.E(api.ErrInvalidInput, err.Error())
	}
	_, done, err := c.begin(ctx)
	if err != nil {
		return api.CompatReport{}, err
	}
	defer done()
	return c.stageAndCheck(ctx, a, r)
}

func (c *Client) stageAndCheck(ctx context.Context, a *archive, r reports) (api.CompatReport, error) {
	r.step("upload", "running", 0)
	if err := r.end("upload", c.stage(ctx, a, r)); err != nil {
		return api.CompatReport{}, err
	}
	r.running("compat")
	rep, err := c.compat(ctx, stagedDaemon)
	if err == nil {
		r.log(rep.Raw)
		if !rep.Compatible {
			r.step("compat", "failed", -1)
			return rep, nil
		}
	}
	return rep, r.end("compat", err)
}

func (c *Client) stage(ctx context.Context, a *archive, r reports) error {
	if err := c.checkSpace(ctx, a, r); err != nil {
		return err
	}
	percent := -1
	in := &counter{r: bytes.NewReader(a.data), total: len(a.data), f: func(p int) {
		if p != percent {
			percent = p
			r.step("upload", "running", p)
		}
	}}
	res, err := c.command(ctx, longCommand, remote("upload"), in)
	if err != nil {
		return err
	}
	if res.code != 0 {
		return failed("upload", res)
	}
	if !digestMatches(a.data, res.out) {
		return api.E(api.ErrChecksum, "")
	}
	res, err = c.command(ctx, longCommand, remote("unpack"), nil)
	if err == nil && res.code != 0 {
		err = failed("unpack", res)
	}
	return err
}

// counter reports how much of the upload was read.
type counter struct {
	r           io.Reader
	total, sent int
	f           func(percent int)
}

func (c *counter) Read(p []byte) (int, error) {
	n, err := c.r.Read(p[:min(len(p), 32<<10)])
	c.sent += n
	if c.total > 0 {
		c.f(c.sent * 100 / c.total)
	}
	return n, err
}

// checkSpace makes sure that neither the staging nor the installation can fill a file system.
func (c *Client) checkSpace(ctx context.Context, a *archive, r reports) error {
	res, err := c.command(ctx, shortCommand, remote("space"), nil)
	if err != nil {
		return err
	}
	free, used := parseSpace(res.out)
	unpacked := (a.unpacked + 1023) / 1024
	for _, need := range []struct {
		name, label string
		kb          int64
	}{
		// package, unpacked files, and a copy of the installed version for the way back
		{"tmp", "/tmp", int64(len(a.data))/1024 + unpacked + used + spareKB},
		// iDrive can keep the old plugin open, so its space is not free after the removal
		{"root", "/", unpacked + spareRootKB},
		{"data", "/var/local/data", dataKB},
	} {
		have, ok := free[need.name]
		if !ok {
			r.log("could not read the free space of " + need.label)
			continue
		}
		if have < need.kb {
			return api.E(api.ErrNoSpace, fmt.Sprintf("%s: %d KB free, %d KB needed", need.label, have, need.kb))
		}
	}
	return nil
}

// parseSpace reads space.sh. BusyBox puts a long device name on its own line, so the columns are
// taken from all lines together: the free space is the column in front of the first percentage.
func parseSpace(out string) (free map[string]int64, usedKB int64) {
	free = map[string]int64{}
	for _, part := range strings.Split(out, "@@")[1:] {
		name, body, _ := strings.Cut(part, "\n")
		lines := strings.Split(strings.TrimSpace(body), "\n")
		if name == "used" {
			for _, l := range lines {
				if f := strings.Fields(l); len(f) > 0 {
					n, _ := strconv.ParseInt(f[0], 10, 64)
					usedKB += n
				}
			}
			continue
		}
		columns := strings.Fields(strings.Join(lines[1:], " "))
		for i, f := range columns {
			if i > 0 && strings.HasSuffix(f, "%") {
				if n, err := strconv.ParseInt(columns[i-1], 10, 64); err == nil {
					free[name] = n
				}
				break
			}
		}
	}
	return free, usedKB
}

func (c *Client) compat(ctx context.Context, program string) (api.CompatReport, error) {
	res, err := c.command(ctx, compatCommand, remote("compat", shVar{"CARPLAYD", program}), nil)
	if errors.Is(err, errTimeout) {
		return api.CompatReport{Lines: []api.CompatLine{}, Raw: res.text() + "\n(no answer in time)"}, nil
	}
	if err != nil {
		return api.CompatReport{}, err
	}
	return parseCompat(res), nil
}

// parseCompat reads "@level|check|detail" lines. Without any line the check did not run.
func parseCompat(res answer) api.CompatReport {
	rep := api.CompatReport{Raw: res.text(), Lines: []api.CompatLine{}, Compatible: res.code == 0}
	for line := range strings.Lines(res.out) {
		f := strings.SplitN(strings.TrimSpace(line), "|", 3)
		if len(f) != 3 || !strings.HasPrefix(f[0], "@") {
			continue
		}
		l := api.CompatLine{Level: f[0][1:], Check: f[1], Detail: f[2]}
		if l.Level == "block" {
			rep.Compatible = false
		}
		rep.Lines = append(rep.Lines, l)
	}
	if len(rep.Lines) == 0 {
		rep.Compatible = false
	}
	return rep
}

func blockedDetail(rep api.CompatReport) string {
	var out []string
	for _, l := range rep.Lines {
		if l.Level == "block" {
			out = append(out, l.Check+": "+l.Detail)
		}
	}
	if len(out) == 0 {
		return lastLines(rep.Raw, 5)
	}
	return strings.Join(out, "\n")
}

// Install installs a package or updates to it. The user has agreed before.
func (c *Client) Install(ctx context.Context, archivePath, version string, rep api.Reporter) (api.InstallResult, error) {
	r := reports{rep}
	a, err := readArchive(archivePath)
	if err != nil {
		return api.InstallResult{}, api.E(api.ErrInvalidInput, err.Error())
	}
	_, done, err := c.begin(ctx)
	if err != nil {
		return api.InstallResult{}, err
	}
	defer done()
	report, err := c.stageAndCheck(ctx, a, r)
	if err != nil {
		return api.InstallResult{}, err
	}
	if !report.Compatible {
		return api.InstallResult{}, api.E(api.ErrCompatBlocked, blockedDetail(report))
	}
	res, err := c.change(ctx, jobInstall, r)
	if err != nil {
		return res, err
	}
	// The files are checked already. The version is only for the screen.
	res.Version = strings.TrimPrefix(version, "v")
	if l, _, err := c.connected(ctx); err == nil {
		if v, err := readVersion(ctx, l, `"$R/$OPT_REL/carplayd"`); err == nil && v != "?" {
			if v != res.Version {
				r.log("note: the installed program says version " + v)
			}
			res.Version = v
		}
	}
	return res, nil
}

// Uninstall removes CarPlay. With keepSettings the settings and pairings stay on the unit.
func (c *Client) Uninstall(ctx context.Context, keepSettings bool, rep api.Reporter) (api.InstallResult, error) {
	r := reports{rep}
	state, done, err := c.begin(ctx)
	if err != nil {
		return api.InstallResult{}, err
	}
	defer done()
	if state["installed"] != "1" {
		return api.InstallResult{}, api.E(api.ErrInvalidInput, "CarPlay is not installed")
	}
	res, err := c.command(ctx, shortCommand, remote("stage_uninstaller"), strings.NewReader(uninstallScript))
	if err != nil {
		return api.InstallResult{}, err
	}
	if res.code != 0 {
		return api.InstallResult{}, failed("upload", res)
	}
	if !digestMatches([]byte(uninstallScript), res.out) {
		return api.InstallResult{}, api.E(api.ErrChecksum, "")
	}
	kind := jobUninstall
	if keepSettings {
		kind = jobUninstallKeep
	}
	return c.change(ctx, kind, r)
}

// change shows what will happen, saves the settings and runs the job.
func (c *Client) change(ctx context.Context, kind jobKind, r reports) (api.InstallResult, error) {
	var out api.InstallResult
	r.running("dryrun")
	res, err := c.command(ctx, longCommand, remote("dryrun", kind.vars()...), nil)
	if err == nil {
		r.log(res.text())
		if res.code != 0 {
			err = failed("preview", res)
		}
	}
	if err := r.end("dryrun", err); err != nil {
		return out, err
	}
	r.running("backup")
	out.BackupPath, err = c.backup(ctx, r)
	if err := r.end("backup", err); err != nil {
		return out, err
	}
	// Last moment to cancel.
	if err := ctx.Err(); err != nil {
		return out, err
	}
	if err := c.runJob(context.WithoutCancel(ctx), kind, r); err != nil {
		return out, err
	}
	out.NeedsRestart = true
	return out, nil
}

// backup copies settings and pairings to the unit's /tmp and to this computer.
func (c *Client) backup(ctx context.Context, r reports) (string, error) {
	res, err := c.command(ctx, longCommand, remote("backup"), nil)
	if err != nil {
		return "", err
	}
	if res.code != 0 {
		return "", failed("backup", res)
	}
	text, mark, _ := strings.Cut(res.out, "@@")
	r.log(text)
	f := strings.Fields(mark) // saved <count> <kind> <digest>, or none
	if len(f) > 0 && f[0] == "none" {
		r.log("there are no settings to save")
		return "", nil
	}
	if len(f) < 4 || f[0] != "saved" {
		return "", failed("backup", res)
	}
	want, _ := strconv.Atoi(f[1])
	res, err = c.command(ctx, longCommand, remote("backup_get"), nil)
	if err != nil {
		return "", err
	}
	data := []byte(res.out)
	if res.code != 0 {
		return "", failed("backup", res)
	}
	if !digestMatches(data, strings.Join(f[2:], " ")) || countFiles(data) != want {
		return "", api.E(api.ErrChecksum, "settings backup")
	}
	path, err := c.storeBackup(data)
	if err != nil {
		return "", api.E(api.ErrInternal, "cannot save the settings on this computer: "+err.Error())
	}
	r.log(fmt.Sprintf("%d settings files saved to %s", want, path))
	return path, nil
}

func countFiles(b []byte) int {
	n := 0
	tr := tar.NewReader(bytes.NewReader(b))
	for {
		h, err := tr.Next()
		if errors.Is(err, io.EOF) {
			return n
		}
		if err != nil {
			return -1
		}
		if h.Typeflag == tar.TypeReg {
			n++
		}
	}
}

func (c *Client) storeBackup(data []byte) (string, error) {
	root := filepath.Join(c.dataDir, "backups")
	if err := os.MkdirAll(root, 0o700); err != nil {
		return "", err
	}
	stamp := time.Now().Format("20060102-150405")
	dir := filepath.Join(root, stamp)
	for i := 2; ; i++ {
		err := os.Mkdir(dir, 0o700)
		if err == nil {
			break
		}
		if !errors.Is(err, os.ErrExist) || i > 100 {
			return "", err
		}
		dir = filepath.Join(root, fmt.Sprintf("%s-%d", stamp, i))
	}
	path := filepath.Join(dir, "settings.tar")
	return path, writePrivate(path, data)
}
