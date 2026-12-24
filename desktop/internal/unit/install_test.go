//go:build !windows

package unit

import (
	"archive/tar"
	"compress/gzip"
	"context"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit/fakeunit"
)

// settings of a car that is in use, and files that must not be treated as settings.
func useCar(t *testing.T, u *fakeunit.Unit) {
	t.Helper()
	put(t, u, dataPath+"carplay.conf", "wired=1\nwireless=1\nmine=yes\n")
	put(t, u, dataPath+"controllers.bin", "pairing\x00\x01")
	put(t, u, dataPath+"identity.bin", "identity")
	put(t, u, dataPath+"car_speakers", "")
	put(t, u, dataPath+"license.lic", "unknown file of the user")
	put(t, u, dataPath+"app.log", "log\n")
	put(t, u, dataPath+"bootguard", "3")
}

func checkSettings(t *testing.T, u *fakeunit.Unit) {
	t.Helper()
	for n, want := range map[string]string{
		"carplay.conf": "wired=1\nwireless=1\nmine=yes\n", "controllers.bin": "pairing\x00\x01",
		"identity.bin": "identity", "car_speakers": "", "license.lic": "unknown file of the user",
	} {
		if !has(u, dataPath+n) {
			t.Errorf("%s is gone", n)
		} else if got := get(t, u, dataPath+n); got != want {
			t.Errorf("%s = %q", n, got)
		}
	}
	i, err := os.Stat(filepath.Join(u.Root, dataPath, "controllers.bin"))
	if err != nil || i.Mode().Perm() != 0o600 {
		t.Errorf("mode of the pairings: %v", i.Mode())
	}
}

func checkVersion(t *testing.T, u *fakeunit.Unit, version string) {
	t.Helper()
	files, err := fakeunit.Package(deployDir, version)
	if err != nil {
		t.Fatal(err)
	}
	for n, want := range files {
		if p, ok := strings.CutPrefix(n, "install-root/"); ok && get(t, u, p) != string(want) {
			t.Errorf("%s is not from %s", p, version)
		}
	}
	for _, d := range []string{"opt/carplay", pluginPath} {
		i, err := os.Stat(filepath.Join(u.Root, d))
		if err != nil || i.Mode().Perm() != 0o755 {
			t.Errorf("iDrive cannot read %s: %v", d, i.Mode())
		}
	}
}

func checkClean(t *testing.T, u *fakeunit.Unit) {
	t.Helper()
	for _, n := range []string{"tmp/carplay-installer.lock", "tmp/carplay-installer/settings", "tmp/carplay-installer/rollback"} {
		if has(u, n) {
			t.Errorf("%s was left behind", n)
		}
	}
}

func backupNames(t *testing.T, file string) []string {
	t.Helper()
	f, err := os.Open(file)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	i, _ := f.Stat()
	d, _ := os.Stat(filepath.Dir(file))
	if i.Mode().Perm() != 0o600 || d.Mode().Perm() != 0o700 {
		t.Errorf("backup modes %v %v", i.Mode(), d.Mode())
	}
	var names []string
	for tr := tar.NewReader(f); ; {
		h, err := tr.Next()
		if err != nil {
			break
		}
		if h.Typeflag == tar.TypeReg {
			names = append(names, filepath.Base(h.Name))
		}
	}
	slices.Sort(names)
	return names
}

func TestFreshInstallAndUninstall(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	before := snapshot(t, u)
	rec := &recorder{}
	res, err := c.Install(t.Context(), pack(t, "1.2.3-beta.1", nil), "v1.2.3-beta.1", rec.reporter())
	if err != nil {
		t.Fatalf("%v\n%s", err, rec.log())
	}
	if want := (api.InstallResult{Version: "1.2.3-beta.1", NeedsRestart: true}); res != want {
		t.Errorf("got %+v", res)
	}
	want := "upload:running upload:done compat:running compat:done dryrun:running dryrun:done backup:running backup:done " +
		"backup:running backup:done install:running install:done restore:running restore:done verify:running verify:done"
	if got := rec.path(); got != want {
		t.Errorf("steps: %s", got)
	}
	checkVersion(t, u, "1.2.3-beta.1")
	checkClean(t, u)
	if conf := get(t, u, dataPath+"carplay.conf"); !strings.Contains(conf, "wired=0") {
		t.Errorf("not the safe defaults: %s", conf)
	}
	i, err := c.Info(t.Context())
	if err != nil || i.InstalledVersion != "1.2.3-beta.1" || !i.HasBackup || i.JobRunning {
		t.Errorf("%+v %v", i, err)
	}

	res, err = c.Uninstall(t.Context(), false, api.Reporter{})
	if err != nil {
		t.Fatal(err)
	}
	if res.Version != "" || !res.NeedsRestart || !slices.Equal(backupNames(t, res.BackupPath), []string{"carplay.conf"}) {
		t.Errorf("%+v", res)
	}
	sameSnapshot(t, before, snapshot(t, u))
	checkClean(t, u)
	_, err = c.Uninstall(t.Context(), false, api.Reporter{})
	wantCode(t, err, api.ErrInvalidInput)
}

func TestUpdateKeepsSettings(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	// A carplay.conf from before the first installation gives a RESTORE line in the manifest:
	// uninstall.sh then brings this old file back, also with --keep-data.
	put(t, u, dataPath+"carplay.conf", "old=1\n")
	if out, err := runDeploy(t, u, pack(t, "1.0.0", nil), "--mode", "safe"); err != nil {
		t.Fatalf("%v %s", err, out)
	}
	if !strings.Contains(get(t, u, dataPath+".install-backup/manifest.txt"), "RESTORE 0644 "+dataPath+"carplay.conf") {
		t.Fatal("the test does not have the RESTORE line")
	}
	useCar(t, u)
	put(t, u, dataPath+"update-pending", "x")
	rec := &recorder{}
	res, err := c.Install(t.Context(), pack(t, "2.0.0", nil), "2.0.0", rec.reporter())
	if err != nil {
		t.Fatalf("%v\n%s", err, rec.log())
	}
	if !strings.Contains(rec.log(), "setting restored: carplay.conf") {
		t.Error("the old carplay.conf did not come back in between: the test proves nothing")
	}
	checkVersion(t, u, "2.0.0")
	checkSettings(t, u)
	checkClean(t, u)
	if has(u, dataPath+"update-pending") {
		t.Error("update-pending is still there")
	}
	if strings.Contains(get(t, u, dataPath+".install-backup/manifest.txt"), "carplay.conf") {
		t.Error("a later removal would bring back an old carplay.conf")
	}
	want := []string{"car_speakers", "carplay.conf", "controllers.bin", "identity.bin", "license.lic"}
	if got := backupNames(t, res.BackupPath); !slices.Equal(got, want) {
		t.Errorf("backup has %v", got)
	}
	// Once more, now on top of our own installation, and then away with the settings kept.
	install(t, c, "3.0.0")
	checkVersion(t, u, "3.0.0")
	checkSettings(t, u)
	if _, err := c.Uninstall(t.Context(), true, api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	checkSettings(t, u)
	if has(u, "opt/carplay") || has(u, pluginPath) || has(u, dataPath+".install-backup") {
		t.Error("still installed")
	}
}

// runDeploy runs install.sh by hand, as in the README.
func runDeploy(t *testing.T, u *fakeunit.Unit, archive string, args ...string) (string, error) {
	t.Helper()
	dir := t.TempDir()
	if out, err := exec.Command("tar", "-xzf", archive, "-C", dir).CombinedOutput(); err != nil {
		t.Fatalf("%v %s", err, out)
	}
	a := append([]string{dir + "/deploy/install.sh", "--root", u.Root, "--stage", dir + "/install-root"}, args...)
	out, err := exec.Command("sh", a...).CombinedOutput()
	return string(out), err
}

func TestInstalledWithoutManifest(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	install(t, c, "1.0.0")
	useCar(t, u)
	if err := os.RemoveAll(filepath.Join(u.Root, dataPath, ".install-backup")); err != nil {
		t.Fatal(err)
	}
	put(t, u, "opt/carplay/carplayd", "damaged")
	if err := os.Chmod(filepath.Join(u.Root, "opt/carplay/carplayd"), 0o755); err != nil {
		t.Fatal(err)
	}
	i, err := c.Info(t.Context())
	if err != nil || i.InstalledVersion != "?" || i.HasBackup {
		t.Fatalf("%+v %v", i, err)
	}
	install(t, c, "2.0.0")
	checkVersion(t, u, "2.0.0")
	checkSettings(t, u)

	// Uninstall without a backup directory uses the script that is part of the app.
	if err := os.RemoveAll(filepath.Join(u.Root, dataPath, ".install-backup")); err != nil {
		t.Fatal(err)
	}
	if _, err := c.Uninstall(t.Context(), true, api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	checkSettings(t, u)
	if has(u, "opt/carplay") || has(u, pluginPath) {
		t.Error("still installed")
	}
}

func TestFailedInstallRollsBack(t *testing.T) {
	t.Parallel()
	for name, c := range map[string]struct {
		update       bool
		break_       func(*testing.T, *fakeunit.Unit)
		detail, last string
	}{
		"update": {true, func(t *testing.T, u *fakeunit.Unit) {
			put(t, u, "fake/cp.fail", "install-root/"+pluginPath+"EntryCarPlay.xml")
		}, "previous version is installed again", "restore:done"},
		"update, last file": {true, func(t *testing.T, u *fakeunit.Unit) {
			put(t, u, "fake/cp.fail", "deploy/99-ipod_entrycarplay")
		}, "previous version is installed again", "restore:done"},
		"update, / stays writable": {true, func(t *testing.T, u *fakeunit.Unit) {
			put(t, u, "fake/cp.fail", "install-root/"+pluginPath+"EntryCarPlay.xml")
			put(t, u, "fake/mount.ro.fail", "")
		}, "previous version is installed again. The system partition could not be made read-only again: restart the head unit before you drive", "restore:done"},
		"first installation, / stays writable": {false, func(t *testing.T, u *fakeunit.Unit) {
			put(t, u, "fake/cp.fail", "install-root/"+pluginPath+"EntryCarPlay.xml")
			put(t, u, "fake/mount.ro.fail", "")
		}, "CarPlay is not installed. The system partition could not be made read-only again: restart the head unit before you drive", "restore:done"},
		"first installation": {false, func(t *testing.T, u *fakeunit.Unit) {
			put(t, u, "fake/cp.fail", "install-root/"+pluginPath+"EntryCarPlay.xml")
		}, "CarPlay is not installed", "restore:done"},
		"copy for the way back": {true, func(t *testing.T, u *fakeunit.Unit) {
			put(t, u, "fake/cp.fail", "-pPR")
		}, "Nothing was changed", "backup:failed"},
		"way back fails too": {true, func(t *testing.T, u *fakeunit.Unit) {
			// Everything after the first copy into / fails.
			put(t, u, "fake/bin/cp", "#!/bin/sh\nF=$CARPLAY_ROOT/fake\ncase \"$*\" in *install-root*) : > $F/broken ;; esac\n"+
				"[ -f $F/broken ] && exit 1\nexec /bin/cp \"$@\"\n")
			if err := os.Chmod(filepath.Join(u.Root, "fake/bin/cp"), 0o755); err != nil {
				t.Fatal(err)
			}
		}, "could NOT be restored completely", "restore:failed"},
	} {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			u, cl := connect(t)
			if c.update {
				install(t, cl, "1.0.0")
				put(t, u, "etc/systemd/system/x", "")
				os.MkdirAll(filepath.Join(u.Root, "etc/systemd/system/multi-user.target.wants"), 0o755)
				os.Symlink("../entry-carplay.service", filepath.Join(u.Root, "etc/systemd/system/multi-user.target.wants/entry-carplay.service"))
			}
			useCar(t, u)
			before := snapshot(t, u)
			c.break_(t, u)
			rec := &recorder{}
			_, err := cl.Install(t.Context(), pack(t, "2.0.0", nil), "2.0.0", rec.reporter())
			wantCode(t, err, api.ErrInstallFailed)
			if !strings.Contains(err.Error(), c.detail) {
				t.Errorf("detail: %v", err)
			}
			if got := rec.path(); !strings.HasSuffix(got, c.last) {
				t.Errorf("steps: %s", got)
			}
			checkSettings(t, u)
			if c.last == "restore:failed" {
				if !has(u, "tmp/carplay-installer/rollback/opt/carplay/carplayd") {
					t.Error("the copies are gone")
				}
				// A new attempt repairs it.
				os.Remove(filepath.Join(u.Root, "fake/broken"))
				put(t, u, "fake/bin/cp", "#!/bin/sh\nexec /bin/cp \"$@\"\n")
				os.Chmod(filepath.Join(u.Root, "fake/bin/cp"), 0o755)
				install(t, cl, "2.0.0")
				checkVersion(t, u, "2.0.0")
				checkSettings(t, u)
				return
			}
			sameSnapshot(t, before, snapshot(t, u))
			checkClean(t, u)
			if c.last == "restore:done" && c.update {
				calls := strings.TrimSpace(get(t, u, "fake/calls"))
				if !strings.Contains(calls, "mount -o remount,rw /\nmount -o remount,ro /") {
					t.Errorf("calls: %s", calls)
				}
			}
		})
	}
}

func TestFailedUninstallRollsBack(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	install(t, c, "1.0.0")
	useCar(t, u)
	manifest := dataPath + ".install-backup/manifest.txt"
	put(t, u, manifest, get(t, u, manifest)+"RESTORE 0644 etc/not-there\n")
	before := snapshot(t, u)
	_, err := c.Uninstall(t.Context(), true, api.Reporter{})
	// The preview finds it before anything is changed.
	wantCode(t, err, api.ErrInternal)
	sameSnapshot(t, before, snapshot(t, u))

	// The same in the job itself.
	put(t, u, manifest, strings.Replace(get(t, u, manifest), "RESTORE 0644 etc/not-there\n", "", 1))
	put(t, u, dataPath+".install-backup/uninstall.sh", strings.Replace(uninstallScript,
		"    remove_runtime_data_files\n", "    [ $DRY_RUN = 1 ] || exit 1\n", 1))
	before = snapshot(t, u)
	_, err = c.Uninstall(t.Context(), true, api.Reporter{})
	wantCode(t, err, api.ErrInstallFailed)
	if !strings.Contains(err.Error(), "previous version is installed again") {
		t.Error(err)
	}
	sameSnapshot(t, before, snapshot(t, u))
}

func TestConnectionDropDuringJob(t *testing.T) {
	t.Parallel()
	for name, c := range map[string]struct {
		away  time.Duration
		found bool
	}{"comes back": {time.Second, true}, "stays away": {0, false}} {
		t.Run(name, func(t *testing.T) {
			t.Parallel()
			u, cl := connect(t)
			install(t, cl, "1.0.0")
			useCar(t, u)
			put(t, u, "fake/cp.slow", "EntryCarPlay.xml")
			if !c.found {
				cl.reconnectFor = time.Second
			}
			rec := &recorder{}
			ctx, cancel := context.WithCancel(t.Context())
			defer cancel()
			rec.hook = func(p api.Progress) {
				if p.Step == "install" && p.State == "running" {
					cancel() // too late: the job goes on
					u.StopListening()
					u.Drop()
					if c.found {
						time.AfterFunc(c.away, func() { u.Listen() })
					}
				}
			}
			res, err := cl.Install(ctx, pack(t, "2.0.0", nil), "2.0.0", rec.reporter())
			if c.found {
				if err != nil {
					t.Fatalf("%v\n%s", err, rec.log())
				}
				if res.Version != "2.0.0" || res.BackupPath == "" {
					t.Errorf("%+v", res)
				}
			} else {
				wantCode(t, err, api.ErrConnectionLost)
				if res.BackupPath == "" {
					t.Error("the backup path is lost")
				}
				if err := u.Listen(); err != nil {
					t.Fatal(err)
				}
				i, err := cl.Info(t.Context())
				if err != nil || !i.JobRunning {
					t.Fatalf("%+v %v", i, err)
				}
				_, err = cl.Install(t.Context(), pack(t, "3.0.0", nil), "3.0.0", api.Reporter{})
				wantCode(t, err, api.ErrJobRunning)
				wantCode(t, cl.Restart(t.Context()), api.ErrJobRunning)
				for i.JobRunning {
					time.Sleep(200 * time.Millisecond)
					if i, err = cl.Info(t.Context()); err != nil {
						t.Fatal(err)
					}
				}
			}
			checkVersion(t, u, "2.0.0")
			checkSettings(t, u)
			checkClean(t, u)
		})
	}
}

func TestCancelBeforeJob(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	before := snapshot(t, u)
	ctx, cancel := context.WithCancel(t.Context())
	defer cancel()
	rec := &recorder{hook: func(p api.Progress) {
		if p.Step == "backup" && p.State == "done" {
			cancel()
		}
	}}
	if _, err := c.Install(ctx, pack(t, "1.0.0", nil), "1.0.0", rec.reporter()); err != context.Canceled {
		t.Fatal(err)
	}
	sameSnapshot(t, before, snapshot(t, u))
	if _, err := c.Info(t.Context()); err != nil {
		t.Fatal(err)
	}
}

func TestLocks(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	file := pack(t, "1.0.0", nil)

	// Another computer's job (cmdline must contain "carplay-installer" for Linux /proc check).
	other := exec.Command("sh", "-c", "sleep 60", "carplay-installer/job.sh")
	if err := other.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = other.Process.Kill(); _ = other.Wait() })
	put(t, u, "tmp/carplay-installer.lock/pid", strconv.Itoa(other.Process.Pid))
	i, err := c.Info(t.Context())
	if err != nil {
		t.Fatal(err)
	}
	if !i.JobRunning {
		t.Error("the running job is not reported")
	}
	_, err = c.CheckCompat(t.Context(), file, api.Reporter{})
	wantCode(t, err, api.ErrJobRunning)
	_, err = c.Uninstall(t.Context(), true, api.Reporter{})
	wantCode(t, err, api.ErrJobRunning)
	res, err := c.command(t.Context(), shortCommand, remote("launch", shVar{"JOB_ID", "x"}, shVar{"JOB_SIZE", "2"}), strings.NewReader(":\n"))
	if err != nil || !strings.Contains(res.out, "@@busy") {
		t.Errorf("%+v %v", res, err)
	}

	// Its process is gone: the lock does not count any more.
	other.Process.Kill()
	other.Wait()
	if i, err = c.Info(t.Context()); err != nil || i.JobRunning {
		t.Errorf("%+v %v", i, err)
	}
	if _, err := c.Install(t.Context(), file, "1.0.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	// A lock without a process id
	if err := os.Mkdir(filepath.Join(u.Root, "tmp/carplay-installer.lock"), 0o755); err != nil {
		t.Fatal(err)
	}
	install(t, c, "2.0.0")
	checkClean(t, u)

	// An incomplete job script must not run.
	res, err = c.command(t.Context(), shortCommand, remote("launch", shVar{"JOB_ID", "x"}, shVar{"JOB_SIZE", "99"}), strings.NewReader("touch ran\n"))
	if err != nil || !strings.Contains(res.out, "@@short") || has(u, "ran") || has(u, "tmp/carplay-installer.lock") {
		t.Errorf("%+v %v", res, err)
	}
}

func TestJobKilled(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	put(t, u, "fake/cp.slow", "EntryCarPlay.xml")
	rec := &recorder{hook: func(p api.Progress) {
		if p.Step == "install" && p.State == "running" {
			pid, _ := strconv.Atoi(strings.TrimSpace(get(t, u, "tmp/carplay-installer.lock/pid")))
			exec.Command("kill", "-9", strconv.Itoa(pid)).Run()
		}
	}}
	_, err := c.Install(t.Context(), pack(t, "1.0.0", nil), "1.0.0", rec.reporter())
	wantCode(t, err, api.ErrInstallFailed)
	if !strings.Contains(err.Error(), "not known") {
		t.Error(err)
	}
}

func TestCompat(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	file := pack(t, "1.0.0", nil)
	before := snapshot(t, u)
	rep, err := c.CheckCompat(t.Context(), file, api.Reporter{})
	if err != nil || !rep.Compatible || len(rep.Lines) != 4 {
		t.Fatalf("%+v %v", rep, err)
	}
	if l := rep.Lines[2]; l != (api.CompatLine{Level: "warn", Check: "killswitch", Detail: "a detail with a | in it"}) {
		t.Errorf("%+v", l)
	}
	for name, f := range map[string]struct{ text, rc, detail string }{
		"block":        {"@ok|a|b\n@block|hmi_abi|missing symbol\n", "1", "hmi_abi: missing symbol"},
		"block, rc 0":  {"@block|tap|no\n", "0", "tap: no"},
		"rc only":      {"@ok|a|b\nSegmentation fault\n", "139", "Segmentation fault"},
		"empty output": {"", "0", ""},
	} {
		put(t, u, "fake/compat.txt", f.text)
		put(t, u, "fake/compat.rc", f.rc)
		rep, err := c.CheckCompat(t.Context(), file, api.Reporter{})
		if err != nil || rep.Compatible {
			t.Errorf("%s: %+v %v", name, rep, err)
		}
		rec := &recorder{}
		_, err = c.Install(t.Context(), file, "1.0.0", rec.reporter())
		wantCode(t, err, api.ErrCompatBlocked)
		if !strings.Contains(err.Error(), f.detail) {
			t.Errorf("%s: %v", name, err)
		}
		if !strings.HasSuffix(rec.path(), "compat:failed") {
			t.Errorf("%s: %s", name, rec.path())
		}
	}
	sameSnapshot(t, before, snapshot(t, u))
}

func TestNoSpace(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	file := pack(t, "1.0.0", nil)
	before := snapshot(t, u)
	for _, f := range []string{"fake/df.tmp", "fake/df.root"} {
		put(t, u, f, "900")
		_, err := c.Install(t.Context(), file, "1.0.0", api.Reporter{})
		wantCode(t, err, api.ErrNoSpace)
		os.Remove(filepath.Join(u.Root, f))
	}
	sameSnapshot(t, before, snapshot(t, u))
}

func TestParseSpace(t *testing.T) {
	free, used := parseSpace(`@@tmp
Filesystem           1K-blocks      Used Available Use% Mounted on
tmpfs                   204800      1024    203776   0% /tmp
@@root
Filesystem           1K-blocks      Used Available Use% Mounted on
/dev/disk/by-partlabel/system
                        500000    100000     12345  98% /
@@data
df: /var/local/data: can't find mount point
@@used
2048	/opt/carplay
200	/opt/x
`)
	if free["tmp"] != 203776 || free["root"] != 12345 || used != 2248 {
		t.Errorf("%v %d", free, used)
	}
	if _, ok := free["data"]; ok {
		t.Error("data")
	}
}

func TestArchiveChecks(t *testing.T) {
	t.Parallel()
	if _, err := readArchive(pack(t, "1.0.0", nil)); err != nil {
		t.Fatal(err)
	}
	for _, missing := range requiredFiles {
		if _, err := readArchive(pack(t, "1.0.0", func(f map[string][]byte) { delete(f, missing) })); err == nil {
			t.Errorf("accepted without %s", missing)
		}
	}
	for _, extra := range []string{"install-root/../../etc/passwd", "other/file", "x", "deploy/a b", "deploy/$(x)", "install-rootx/a"} {
		if _, err := readArchive(pack(t, "1.0.0", func(f map[string][]byte) { f[extra] = []byte("x") })); err == nil {
			t.Errorf("accepted %q", extra)
		}
	}
	if _, err := readArchive(pack(t, "1.0.0", func(f map[string][]byte) { f[pluginDir+"EntryCarPlay"] = []byte("x") })); err == nil {
		t.Error("accepted two different plugins")
	}
	special := func(h tar.Header) string {
		p := filepath.Join(t.TempDir(), "a.tar.gz")
		f, _ := os.Create(p)
		gz := gzip.NewWriter(f)
		tw := tar.NewWriter(gz)
		tw.WriteHeader(&h)
		tw.Close()
		gz.Close()
		f.Close()
		return p
	}
	for _, h := range []tar.Header{
		{Name: "deploy/link", Typeflag: tar.TypeSymlink, Linkname: "/etc"},
		{Name: "deploy/link", Typeflag: tar.TypeLink, Linkname: "deploy/install.sh"},
		{Name: "deploy/dev", Typeflag: tar.TypeChar},
		{Name: "/deploy/abs", Typeflag: tar.TypeReg},
		{Name: "/", Typeflag: tar.TypeDir},
		{Name: "../", Typeflag: tar.TypeDir},
	} {
		_, err := readArchive(special(h))
		if err == nil || strings.Contains(err.Error(), "missing") {
			t.Errorf("%+v: %v", h.Name, err)
		}
	}
	whole, _ := os.ReadFile(pack(t, "1.0.0", nil))
	cut := filepath.Join(t.TempDir(), "cut")
	os.WriteFile(cut, whole[:len(whole)-6], 0o600)
	if _, err := readArchive(cut); err == nil {
		t.Error("accepted a cut file")
	}
	// The caller gets a code, and the unit is not touched.
	u, c := connect(t)
	n := len(u.Commands())
	_, err := c.Install(t.Context(), cut, "1", api.Reporter{})
	wantCode(t, err, api.ErrInvalidInput)
	if len(u.Commands()) != n {
		t.Error("something was sent")
	}
}

func TestDamagedUpload(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	for _, tool := range []string{"sha256sum", "md5sum"} {
		put(t, u, "fake/bin/"+tool, "#!/bin/sh\ncat >/dev/null\necho 0000 -\n")
		os.Chmod(filepath.Join(u.Root, "fake/bin", tool), 0o755)
	}
	_, err := c.CheckCompat(t.Context(), pack(t, "1.0.0", nil), api.Reporter{})
	wantCode(t, err, api.ErrChecksum)
	if has(u, "tmp/carplay-stage") {
		t.Error("a damaged package was unpacked")
	}
}
