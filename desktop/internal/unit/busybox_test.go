//go:build !windows

package unit

import (
	"archive/tar"
	"bytes"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/unit/fakeunit"
)

// TestBusyBox runs the real scripts with a BusyBox shell and without CARPLAY_ROOT, so they use the
// same absolute paths as on a unit. The container is the root file system. It needs Docker.
//
// The unit has BusyBox 1.21.1, for which there is no image; 1.27 is the oldest one for arm64 and
// amd64. Set UNIT_TEST_BUSYBOX to an own image to test with another version. Emulated processors do not work well: programs crash now and then.
func TestBusyBox(t *testing.T) {
	if testing.Short() {
		t.Skip("short")
	}
	t.Parallel()
	image := os.Getenv("UNIT_TEST_BUSYBOX")
	if image == "" {
		image = "busybox:1.27"
	}
	if out, err := exec.Command("docker", "version").CombinedOutput(); err != nil {
		t.Skipf("no Docker: %v %s", err, out)
	}
	id, err := exec.Command("docker", "run", "-d", "--rm", "--pull=missing", "--network=none", image, "sleep", "600").Output()
	if err != nil {
		t.Skipf("cannot start %s: %v", image, err)
	}
	ctr := strings.TrimSpace(string(id))
	t.Cleanup(func() { exec.Command("docker", "rm", "-f", ctr).Run() })

	var files bytes.Buffer
	tw := tar.NewWriter(&files)
	for _, d := range append(fakeunit.Dirs(), "fake/bin") {
		tw.WriteHeader(&tar.Header{Name: d + "/", Typeflag: tar.TypeDir, Mode: 0o755})
	}
	for n, f := range fakeunit.Files() {
		tw.WriteHeader(&tar.Header{Name: n, Typeflag: tar.TypeReg, Mode: int64(f.Mode), Size: int64(len(f.Text))})
		tw.Write([]byte(f.Text))
	}
	tw.Close()
	cp := exec.Command("docker", "exec", "-i", ctr, "tar", "-xf", "-", "-C", "/")
	cp.Stdin = &files
	if out, err := cp.CombinedOutput(); err != nil {
		t.Fatalf("%v %s", err, out)
	}
	command := func(c string) *exec.Cmd {
		return exec.Command("docker", "exec", "-i", "-e", "PATH=/fake/bin:/bin:/sbin:/usr/bin:/usr/sbin", ctr, "sh", "-c", c)
	}
	sh := func(c string) string {
		t.Helper()
		out, err := command(c).CombinedOutput()
		if err != nil {
			t.Fatalf("%s: %v %s", c, err, out)
		}
		return string(out)
	}
	t.Log(strings.SplitN(sh("busybox | cat"), "\n", 2)[0])

	u := startFake(t, fakeunit.Options{Command: command, OldServer: true})
	c := testClient(t)
	if _, err := c.Connect(t.Context(), request(u)); err != nil {
		t.Fatal(err)
	}
	const conf = "/var/local/data/CarPlay/carplay.conf"
	const all = "cd /; find opt etc/udev etc/systemd var/local -type f | sort | while read -r f; do ls -l $f | cut -c1-10; md5sum $f; done"
	sh("mkdir -p /var/local/data/CarPlay; echo old=1 > " + conf)
	empty := sh(all)

	// First installation
	rec := &recorder{}
	if _, err := c.Install(t.Context(), pack(t, "1.0.0", nil), "1.0.0", rec.reporter()); err != nil {
		t.Fatalf("%v\n%s", err, rec.log())
	}
	if calls := sh("cat /fake/calls"); calls != "mount -o remount,rw /\nmount -o remount,ro /\nudevadm control --reload-rules\n" {
		t.Errorf("calls:\n%s", calls)
	}
	sh("cd /var/local/data/CarPlay; echo mine=1 > carplay.conf; umask 077; echo pairing > controllers.bin; : > car_speakers; echo 'device connected name=\"Zeynep\" model=\"x\"' > carplayd.log")
	first := sh(all)

	// Update that fails and goes back
	sh("echo EntryCarPlay.xml > /fake/cp.fail; : > /fake/calls")
	rec = &recorder{}
	_, err = c.Install(t.Context(), pack(t, "2.0.0", nil), "2.0.0", rec.reporter())
	// The copy for the way back has another argument, so only install.sh fails.
	wantCode(t, err, api.ErrInstallFailed)
	if !strings.Contains(err.Error(), "previous version is installed again") {
		t.Errorf("%v\n%s", err, rec.log())
	}
	if got := sh(all); got != first {
		t.Errorf("not the same after the way back:\n%s\n%s", first, got)
	}
	if calls := sh("grep mount /fake/calls | tr '\\n' ';'"); !strings.HasSuffix(calls, "mount -o remount,rw /;mount -o remount,ro /;") {
		t.Errorf("/ stays writable: %s", calls)
	}
	sh("rm /fake/cp.fail")

	// Update while the connection breaks and the job gets a hang-up signal
	sh("echo EntryCarPlay.xml > /fake/cp.slow")
	rec = &recorder{hook: func(p api.Progress) {
		if p.Step == "install" && p.State == "running" {
			u.Drop()
			out, err := command(`for p in /proc/[0-9]*; do
    p=${p#/proc/}
    case "$(tr '\000' ' ' < /proc/$p/cmdline)" in
        *sh\ -c\ trap*|*sh\ /tmp/carplay-installer/job.sh*) [ $p = $$ ] || { kill -HUP $p; echo "hung up $p"; } ;;
    esac
done 2>/dev/null`).CombinedOutput()
			if n := strings.Count(string(out), "hung up"); n < 2 {
				t.Errorf("signal sent to %d shells: %v %s", n, err, out)
			}
		}
	}}
	res, err := c.Install(t.Context(), pack(t, "2.0.0", nil), "2.0.0", rec.reporter())
	if err != nil || res.Version != "2.0.0" {
		t.Fatalf("%+v %v\n%s", res, err, rec.log())
	}
	sh("rm /fake/cp.slow")
	if got := sh("cd /var/local/data/CarPlay; cat carplay.conf controllers.bin; ls -l controllers.bin | cut -c1-10; [ -f car_speakers ] && echo speakers"); got != "mine=1\npairing\n-rw-------\nspeakers\n" {
		t.Errorf("settings: %q", got)
	}
	if got := backupNames(t, res.BackupPath); strings.Join(got, " ") != "car_speakers carplay.conf controllers.bin" {
		t.Errorf("backup: %v", got)
	}
	if got := sh("ls -ld /opt/carplay /opt/hmi/data/ro/Plugins/EntryCarPlay | cut -c1-10 | sort -u; ls -d /tmp/*.lock /tmp/carplay-installer/rollback 2>/dev/null; :"); got != "drwxr-xr-x\n" {
		t.Errorf("after the update: %q", got)
	}

	// A lock of a process that is not ours does not count.
	sh("mkdir /tmp/carplay-installer.lock; echo 1 > /tmp/carplay-installer.lock/pid")
	if i, err := c.Info(t.Context()); err != nil || i.JobRunning || i.InstalledVersion != "2.0.0" {
		t.Errorf("%+v %v", i, err)
	}

	c.maxLog = 200 << 10
	sh("i=0; while [ $i -lt 5000 ]; do echo 'a line of the log that is one hundred bytes long, a line of the log that is one hundred bytes long'; i=$((i+1)); done > /var/local/data/CarPlay/app.log")
	zip := filepath.Join(t.TempDir(), "logs.zip")
	if err := c.SaveLogs(t.Context(), zip, "1", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	z := readZip(t, zip)
	if strings.Contains(z["carplayd.log"], "Zeynep") || z["carplayd.log"] == "" || z["compat.txt"] == "" || len(z["app.log"]) < c.maxLog-4096 {
		t.Errorf("zip: %d bytes of app.log, %q", len(z["app.log"]), z["carplayd.log"])
	}

	// Away with everything: only what was there before is left.
	if _, err := c.Uninstall(t.Context(), false, api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	if got := sh(all); !strings.Contains(got, "carplay.conf") || strings.Contains(got, "EntryCarPlay") || strings.Contains(got, "controllers.bin") {
		t.Errorf("after the removal:\n%s\nbefore:\n%s", got, empty)
	}
}
