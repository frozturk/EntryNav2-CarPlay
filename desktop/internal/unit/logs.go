package unit

import (
	"archive/zip"
	"context"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

const missingFile = 44 // exit code of logfile.sh

// Settings backups, pairings and core dumps are never part of the zip.
var logFiles = []struct{ name, path string }{
	{"app.log", `"$DATA/app.log"`},
	{"app.old.log", `"$DATA/app.old.log"`},
	{"carplayd.log", `"$DATA/carplayd.log"`},
	{"carplayd.old.log", `"$DATA/carplayd.old.log"`},
	{"entry-carplay-service.log", `"$R/tmp/entry-carplay-service.log"`},
	{"carplay.conf", `"$DATA/carplay.conf"`},
}

type logEntry struct{ name, text string }

// SaveLogs writes the unit's logs without private data to a zip file. Nothing on the unit changes.
func (c *Client) SaveLogs(ctx context.Context, zipPath, appVersion string, rep api.Reporter) error {
	r := reports{rep}
	r.running("logs")
	err := c.saveLogs(ctx, zipPath, appVersion, r)
	return r.end("logs", err)
}

func (c *Client) saveLogs(ctx context.Context, zipPath, appVersion string, r reports) error {
	l, t, err := c.connected(ctx)
	if err != nil {
		return err
	}
	info, err := c.info(ctx, l, t)
	if err != nil {
		return err
	}
	var files []logEntry
	var notes strings.Builder
	for i, f := range logFiles {
		res, err := c.command(ctx, longCommand, remote("logfile",
			shVar{"LOGFILE", f.path}, shVar{"LOGMAX", strconv.Itoa(c.maxLog)}), nil)
		if err != nil {
			return err
		}
		kind, text, _ := strings.Cut(res.out, "\n")
		switch {
		case res.code == missingFile:
			fmt.Fprintf(&notes, "%s: not on the unit\n", f.name)
			continue
		case res.code != 0 || !strings.HasPrefix(kind, "@@"):
			fmt.Fprintf(&notes, "%s: could not be read (%s)\n", f.name, lastLines(res.stderr, 1))
			continue
		case kind == "@@cut":
			// The first line is not complete, so the rules could miss something in it.
			_, text, _ = strings.Cut(text, "\n")
			fmt.Fprintf(&notes, "%s: only the last part\n", f.name)
		}
		if len(text) > c.maxLog { // it grew while it was read
			_, text, _ = strings.Cut(text[len(text)-c.maxLog:], "\n")
		}
		files = append(files, logEntry{f.name, text})
		r.log(fmt.Sprintf("%s: %d bytes", f.name, len(text)))
		r.step("logs", "running", (i+1)*80/len(logFiles))
	}
	if info.InstalledVersion != "" {
		rep, err := c.compat(ctx, `"$R/$OPT_REL/carplayd"`)
		if err != nil {
			return err
		}
		files = append(files, logEntry{"compat.txt", rep.Raw + "\n"})
	}
	sys, err := c.command(ctx, shortCommand, remote("sysinfo"), nil)
	if err != nil {
		return err
	}
	version := info.InstalledVersion
	if version == "" {
		version = "not installed"
	}
	files = append(files, logEntry{"info.txt", fmt.Sprintf(
		"saved: %s\ninstaller: %s\nfirmware: %s\ncarplay: %s\n%s\n%s",
		time.Now().UTC().Format(time.RFC3339), appVersion, info.Firmware, version, notes.String(), sys.text()+"\n")})

	red := &redactor{}
	for _, f := range files {
		red.learn(f.text)
	}
	for i := range files {
		files[i].text = red.redact(files[i].text)
	}
	if err := ctx.Err(); err != nil {
		return err
	}
	if err := writeZip(zipPath, files); err != nil {
		return api.E(api.ErrInternal, "cannot write the zip file: "+err.Error())
	}
	return nil
}

// writeZip creates the file completely or not at all.
func writeZip(path string, files []logEntry) (err error) {
	tmp, err := os.CreateTemp(filepath.Dir(path), ".entrynav2-logs-*")
	if err != nil {
		return err
	}
	defer func() {
		if err != nil {
			tmp.Close()
			os.Remove(tmp.Name())
		}
	}()
	z := zip.NewWriter(tmp)
	for _, f := range files {
		w, err := z.CreateHeader(&zip.FileHeader{Name: f.name, Method: zip.Deflate, Modified: time.Now()})
		if err != nil {
			return err
		}
		if _, err := io.WriteString(w, f.text); err != nil {
			return err
		}
	}
	if err := z.Close(); err != nil {
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), path)
}
