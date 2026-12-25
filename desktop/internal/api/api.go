// Package api holds the types shared by the backend packages and the frontend (as JSON).
package api

// Error codes the frontend translates. Backend errors that the user can act on are *Error.
const (
	ErrNoCable        = "no_cable"          // no interface with a link-local address, unit not reachable
	ErrUnitNotFound   = "unit_not_found"    // interface is there, nothing answers
	ErrSSHClosed      = "ssh_closed"        // host answers but refuses the SSH port
	ErrAuthFailed     = "auth_failed"       // wrong password
	ErrHostKeyChanged = "host_key_changed"  // Detail = new fingerprint
	ErrNotConnected   = "not_connected"     //
	ErrNotEntryNav2   = "not_entrynav2"     // SSH works but this is not the expected head unit
	ErrCompatBlocked  = "compat_blocked"    // Detail = @block lines
	ErrConnectionLost = "connection_lost"   // while a job may still be running on the unit
	ErrJobRunning     = "job_running"       // another install job is running on the unit
	ErrNoSpace        = "no_space"          //
	ErrInstallFailed  = "install_failed"    // Detail = last log lines
	ErrChecksum       = "checksum_mismatch" //
	ErrSignature      = "signature_invalid" // app update manifest
	ErrOffline        = "offline"           // GitHub not reachable
	ErrRateLimited    = "rate_limited"      // GitHub API limit
	ErrUpdateLocation = "update_location"   // app runs from a place it cannot replace (dmg, read-only)
	ErrCancelled      = "cancelled"         //
	ErrInvalidInput   = "invalid_input"     //
	ErrInternal       = "internal"          //
)

// Error is an error with a stable code. Error() is "code: detail".
type Error struct {
	Code   string `json:"code"`
	Detail string `json:"detail"`
}

func (e *Error) Error() string {
	if e.Detail == "" {
		return e.Code
	}
	return e.Code + ": " + e.Detail
}

// E builds an *Error.
func E(code, detail string) *Error { return &Error{Code: code, Detail: detail} }

// Found is one discovery result.
type Found struct {
	Host    string `json:"host"`
	SSHOpen bool   `json:"sshOpen"` // false: the host answers but SSH is closed
}

// Discovery is the result of a search. Hosts is sorted, best candidate first.
type Discovery struct {
	HasLinkLocal bool    `json:"hasLinkLocal"` // the computer has a 169.254.x.x interface
	Hosts        []Found `json:"hosts"`
}

// ConnectRequest comes from the connection form.
type ConnectRequest struct {
	Host             string `json:"host"`
	Port             int    `json:"port"`
	Password         string `json:"password"`
	AcceptNewHostKey bool   `json:"acceptNewHostKey"`
}

// UnitInfo describes the connected head unit.
type UnitInfo struct {
	Host             string `json:"host"`
	Fingerprint      string `json:"fingerprint"`
	Firmware         string `json:"firmware"`         // /etc/version
	InstalledVersion string `json:"installedVersion"` // "" = CarPlay not installed, "?" = installed, version unknown
	HasBackup        bool   `json:"hasBackup"`        // .install-backup/uninstall.sh is there
	JobRunning       bool   `json:"jobRunning"`
}

// CompatLine is one line of `carplayd --compat`: @level|check|detail.
type CompatLine struct {
	Level  string `json:"level"` // ok, info, warn, block
	Check  string `json:"check"`
	Detail string `json:"detail"`
}

// CompatReport is the result of the compatibility check.
type CompatReport struct {
	Compatible bool         `json:"compatible"`
	Lines      []CompatLine `json:"lines"`
	Raw        string       `json:"raw"`
}

// Release is one CarPlay release that can be installed over SSH.
type Release struct {
	Tag         string `json:"tag"`
	Name        string `json:"name"`
	Channel     string `json:"channel"` // stable, beta, prerelease
	PublishedAt string `json:"publishedAt"`
	Notes       string `json:"notes"` // Markdown from GitHub, untrusted
	URL         string `json:"url"`
	Size        int64  `json:"size"`
	Latest      bool   `json:"latest"`     // newest stable
	Downloaded  bool   `json:"downloaded"` // verified copy in the cache
}

// ReleaseList also works offline, from the cache.
type ReleaseList struct {
	Offline  bool      `json:"offline"`
	Releases []Release `json:"releases"` // newest first
}

// AppUpdate describes a newer version of this app.
type AppUpdate struct {
	Available  bool   `json:"available"`
	Current    string `json:"current"`
	Version    string `json:"version"`
	Prerelease bool   `json:"prerelease"`
	Notes      string `json:"notes"`
	URL        string `json:"url"`
}

// Progress is the payload of the "progress" event.
// Steps: download, upload, compat, dryrun, backup, install, restore, verify, logs, appupdate.
type Progress struct {
	Step    string `json:"step"`
	State   string `json:"state"`   // running, done, failed
	Percent int    `json:"percent"` // -1 = unknown
}

// Reporter receives progress and raw log lines. Both functions may be called from any goroutine.
type Reporter struct {
	Progress func(Progress)
	Log      func(line string)
}

// InstallResult is returned when an install or uninstall finished.
type InstallResult struct {
	Version      string `json:"version"`
	BackupPath   string `json:"backupPath"` // on the computer, "" if there was nothing to back up
	NeedsRestart bool   `json:"needsRestart"`
}
