package unit

import (
	"net/netip"
	"regexp"
	"slices"
	"strings"
)

// The rules start from ios/Packages/InstallerCore/.../LogRedactor.swift. The others come from what
// carplayd, the iDrive plugin and the kernel write into this project's logs.

type rule struct {
	re   *regexp.Regexp
	with string
}

const secretNames = `ssid(?:\[\d+\])?|passwd|password|psk|wpa_passphrase|passphrase|secret|auth_key|api_key|token|pin|pincode|setup_code|device_name|devicename|bt_name|phone_name|contact|caller`

var rules = []rule{
	// CarPlayDaemon: device connected name="..." model="iPhone15,3" (the name can contain quotes)
	{regexp.MustCompile(`(device connected name=").*(" model=")`), `${1}<REDACTED>${2}`},
	{regexp.MustCompile(`(device connected name=")[^<\n].*$`), `${1}<REDACTED>`},

	// Quoted values, also in JSON. A cut line has no closing quote.
	{regexp.MustCompile(`(?i)\b((?:[a-z0-9]+_)*(?:` + secretNames + `|key)"?\s*[=:]\s*)"(?:[^"\\\n]|\\.)*(?:"|\\?$)`), `${1}"<REDACTED>"`},
	{regexp.MustCompile(`(?i)\b((?:[a-z0-9]+_)*(?:` + secretNames + `|key)\s*[=:]\s*)'[^'\n]*(?:'|$)`), `${1}'<REDACTED>'`},
	// Values without quotes can contain spaces: stop at the next name= or at a separator.
	{regexp.MustCompile(`(?i)\b((?:[a-z0-9]+_)*(?:ssid(?:\[\d+\])?|passwd|password|psk|passphrase|secret|device_name|devicename|bt_name|phone_name|contact|caller)[=:])[ \t]*[^"'<\s][^,;)\n]*?([ \t]+[a-z_][a-z0-9_.]*=|[,;)]|$)`), `${1}<REDACTED>${2}`},
	{regexp.MustCompile(`(?i)\b((?:auth_key|api_key|token|pin|pincode|setup_code)\s*[=:]\s*|key=)[^\s,;"'<]+`), `${1}<REDACTED>`},

	// BlueZ paths, MAC addresses, and MAC addresses without separators
	{regexp.MustCompile(`\bdev_(?:[0-9A-Fa-f]{2}_){5}[0-9A-Fa-f]{2}`), `dev_<REDACTED_MAC>`},
	{regexp.MustCompile(`(?i)\b[0-9a-f]{1,2}(?::[0-9a-f]{1,2}){5}\b`), `<REDACTED_MAC>`},
	{regexp.MustCompile(`(?i)\b[0-9a-f]{2}(?:-[0-9a-f]{2}){5}\b`), `<REDACTED_MAC>`},
	{regexp.MustCompile(`(?i)\b(mac|bssid|bdaddr|bt_addr|hwaddr|ethaddr|deviceid)("?\s*[=:]\s*"?)[0-9a-f]{12}\b`), `${1}${2}<REDACTED_MAC>`},
	{regexp.MustCompile(`(?i)(imacaddress[^"\n]*")[0-9a-f]{12}(")`), `${1}<REDACTED_MAC>${2}`},

	// Serial numbers and device ids. "SerialNumber=3" in a kernel line is only an index.
	{regexp.MustCompile(`(?i)\b(serial|serial_?number|udid|uniquedeviceid|imei|iccid)("?\s*[=:]\s*"?)[0-9a-z][0-9a-z._-]{4,}`), `${1}${2}<REDACTED_ID>`},
	{regexp.MustCompile(`\b[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16}\b`), `<REDACTED_UDID>`},
	{regexp.MustCompile(`\b(?:[0-9A-Fa-f]{40}|[0-9A-Fa-f]{24})\b`), `<REDACTED_UDID>`},

	// Vehicle identification numbers
	{regexp.MustCompile(`(?i)\b(?:wba|wbs|wby|wbx|wmw|4us|5ux|5ym|3mw|vba)[a-hj-npr-z0-9]{14}\b`), `<REDACTED_VIN>`},
	{regexp.MustCompile(`(?i)\b(vin)("?\s*[=:]\s*"?)[a-hj-npr-z0-9]{7,17}\b`), `${1}${2}<REDACTED_VIN>`},

	{regexp.MustCompile(`[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}\b`), `<REDACTED_EMAIL>`},
	{regexp.MustCompile(`\+\d[\d ()-]{7,}\d`), `<REDACTED_PHONE>`},
}

var (
	reMenuTitle  = regexp.MustCompile(`(\\?"menuTitle\\?"\s*:\s*\\?")((?:[^"\\\n]|\\[^"\n])*(?:\\"(?:[^",}\\\n]|\\[^"\n])+)*)`)
	reHexID      = regexp.MustCompile(`\b(?:[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-)?[0-9A-Fa-f]{12}\b`)
	reIPv4       = regexp.MustCompile(`\b\d{1,3}(?:\.\d{1,3}){3}\b`)
	reIPv6       = regexp.MustCompile(`(?i)[0-9a-f:]*:[0-9a-f]*:[0-9a-f:]*(?:%[a-z0-9_.-]+)?`)
	reDeviceName = regexp.MustCompile(`(?m)device connected name="(.*)" model="`)
)

// Service ids are the same in every car and phone, and they are needed to read the logs.
var publicUUID = regexp.MustCompile(`(?i)-0000-1000-8000-00805f9b34fb$|-deca-fade-deca-deafdecacafe$|^b7e6c5a0-|^e9459fd0-bcad-|^e5f7a68d-7b0f-`)

// Titles that this project puts into the iDrive menu. Any other title can be a phone or a contact.
var ownTitles = []string{"Apple CarPlay", "Android Auto"}

// redactor removes private data from text. The names of phones found in one file are removed from
// all files, also where a line has no known form.
type redactor struct{ names []string }

// learn collects phone names.
func (r *redactor) learn(text string) {
	for _, m := range reDeviceName.FindAllStringSubmatch(text, -1) {
		n := strings.TrimSpace(m[1])
		if len(n) < 3 || slices.Contains(r.names, n) || slices.Contains([]string{"iPhone", "iphone", "BMW", "CarPlay", "Apple"}, n) {
			continue
		}
		r.names = append(r.names, n)
	}
	// A name can be part of another one.
	slices.SortFunc(r.names, func(a, b string) int { return len(b) - len(a) })
}

func (r *redactor) redact(text string) string {
	lines := strings.SplitAfter(text, "\n")
	for i, l := range lines {
		body := strings.TrimRight(l, "\r\n")
		lines[i] = r.line(body) + l[len(body):]
	}
	return strings.Join(lines, "")
}

func (r *redactor) line(s string) string {
	for _, n := range r.names {
		s = strings.ReplaceAll(s, n, "<REDACTED_NAME>")
	}
	s = reMenuTitle.ReplaceAllStringFunc(s, func(m string) string {
		p := reMenuTitle.FindStringSubmatch(m)
		if strings.TrimSpace(p[2]) == "" {
			return m
		}
		for _, t := range ownTitles {
			if strings.HasPrefix(p[2], t) {
				return m
			}
		}
		return p[1] + "<REDACTED>"
	})
	for _, r := range rules {
		s = r.re.ReplaceAllString(s, r.with)
	}
	s = reHexID.ReplaceAllStringFunc(s, func(m string) string {
		switch {
		case len(m) == 36 && publicUUID.MatchString(m):
			return m
		case len(m) == 36:
			return "<REDACTED_UUID>"
		case strings.Trim(m, "0123456789") == "": // usually a firmware version
			return m
		}
		return "<REDACTED_MAC>"
	})
	s = reIPv6.ReplaceAllStringFunc(s, func(m string) string {
		// "from fe80::1:" has a colon that is not part of the address.
		core := m
		for {
			a, err := netip.ParseAddr(core)
			if err == nil {
				if a.IsLoopback() || a.IsUnspecified() {
					return m
				}
				return "<REDACTED_IPV6>" + m[len(core):]
			}
			if !strings.HasSuffix(core, ":") {
				return m
			}
			core = core[:len(core)-1]
		}
	})
	return reIPv4.ReplaceAllStringFunc(s, func(m string) string {
		a, err := netip.ParseAddr(m)
		if err != nil || linkLocal.Contains(a) || a.IsLoopback() || a.IsUnspecified() {
			return m
		}
		return "<REDACTED_IP>"
	})
}
