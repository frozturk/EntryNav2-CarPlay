//go:build !windows

package unit

import (
	"archive/zip"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/oguzkarcan/EntryNav2-CarPlay/desktop/internal/api"
)

func readZip(t *testing.T, path string) map[string]string {
	t.Helper()
	z, err := zip.OpenReader(path)
	if err != nil {
		t.Fatal(err)
	}
	defer z.Close()
	m := map[string]string{}
	for _, f := range z.File {
		r, err := f.Open()
		if err != nil {
			t.Fatal(err)
		}
		b, _ := io.ReadAll(r)
		r.Close()
		m[f.Name] = string(b)
	}
	return m
}

// Lines in the forms that this project writes, with invented private data.
const privateLog = `12.3 2026-12-23T16:28:01Z [I] daemon: CarPlayDaemon: device connected name="Zeynep's "big" Phone" model="iPhone15,3"
12.4 2026-12-23T16:28:01Z [I] tap: TAP carplay0 up (ifindex=9, mac=fe:12:3d:45:fd:d6)
12.5 2026-12-23T16:28:01Z [I] usb-ncm: iMACAddress string #5 = "FE123D45FDD6" -> host MAC fe:12:3d:45:fd:d6
12.6 2026-12-23T16:28:02Z [I] airplay: airplay rtsp SETUP rtsp://fe80::1c2b:3aff:fe4d:5e6f/1234567890 CSeq 3 -> 200
12.7 2026-12-23T16:28:02Z [I] airplay: airplay rtsp SETUP rtsp://[2001:db8::77]/1234567890 CSeq 3 -> 200
12.8 2026-12-23T16:28:02Z [I] wifi: started hostapd on wlan1 (ssid="BMW Zeynep 1234", channel=36)
12.9 2026-12-23T16:28:02Z [I] wifi: car-native Wi-Fi AP ready on wlan1 (bssid=11:22:33:44:55:66, channel=36)
[  57.12] kernel: usb 1-1: SerialNumber: 00008110001234567890ABCD
[  57.13] kernel: usb 1-1: New USB device strings: Mfr=1, Product=2, SerialNumber=3
[1234] CDS hmi.graphicalContext = '{"graphicalContext":{"visibleContext":12,"menuTitle":"Mehmet Demir","appType":"0"}}'
[1235] CDS hmi.graphicalContext = '{"graphicalContext":{"visibleContext":12,"menuTitle":"Bluetooth: \"Zeynep\" Tel","appType":"0"}}'
[1236] CDS hmi.graphicalContext = '{"graphicalContext":{"visibleContext":12,"menuTitle":"Apple CarPlay: Connecting...","appType":"0"}}'
[1237] CDS hmi.graphicalContext = '{"graphicalContext":{"visibleContext":12,"menuTitle":"Mehmet De
bluez /org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF peer aabbccddeeff lan 192.168.1.42 enet 169.254.1.0 lo 127.0.0.1
controller 9A3C1B2D-1111-4222-8333-ABCDEF012345 service 00000000-deca-fade-deca-deafdecacafe
vin WBA1A11090E123456 and wba1a11090e123456 call +90 532 123 45 67 mail someone@example.com
wpa_passphrase=Super Secret 1
wifi_password='Quoted Secret 42' token=tok123 key=privkey99
udid=00008110-0012345678901234
later the phone Zeynep's "big" Phone went away
`

var privateParts = []string{
	"Zeynep", "fe:12:3d", "FE123D45FDD6", "1c2b:3aff", "2001:db8", "11:22:33", "00008110", "Mehmet", "Demir",
	"AA_BB_CC", "aabbccddeeff", "192.168.1.42", "9A3C1B2D", "A11090E123456", "a11090e123456", "532 123", "someone",
	"Super", "Secret", "tok123", "privkey99",
}

var publicParts = []string{
	`model="iPhone15,3"`, "ifindex=9", "channel=36", "SerialNumber=3", "Apple CarPlay: Connecting...", "169.254.1.0",
	"127.0.0.1", "00000000-deca-fade-deca-deafdecacafe", "2026-12-23T16:28:01Z", "CSeq 3 -> 200", `"appType":"0"`,
}

func TestRedact(t *testing.T) {
	r := &redactor{}
	r.learn(privateLog)
	got := r.redact(privateLog)
	for _, p := range privateParts {
		if strings.Contains(got, p) {
			t.Errorf("%q is still there", p)
		}
	}
	for _, p := range publicParts {
		if !strings.Contains(got, p) {
			t.Errorf("%q was removed", p)
		}
	}
	if strings.Count(got, "\n") != strings.Count(privateLog, "\n") {
		t.Error("lines were lost")
	}
	if t.Failed() {
		t.Log(got)
	}
	// Ordinary lines stay as they are.
	for _, l := range []string{
		"[218] createApp: constructing PluginApp (name=EntryCarPlay)",
		"firmware: 202402191339",
		"voice_key: ready",
		"17.1 2026-12-23T16:28:01Z [I] conn: USB bridge error: consecutive USB URB errors exceeded threshold",
		"@ok|hmi_abi|vtable 172 bytes, 0.4.3-beta.1",
		"[ 1.2] [EntryAadApp] library loaded from /opt/hmi/data/ro//Plugins/EntryAad/libEntryAad.so::x",
		"audio_source: answer 1.2 0xce1 op 0xd: a0 01 a2 0b 3",
		"mfi_i2c=/dev/i2c-0:0x10",
	} {
		if g := (&redactor{}).redact(l); g != l {
			t.Errorf("%q became %q", l, g)
		}
	}
}

func TestSaveLogs(t *testing.T) {
	t.Parallel()
	u, c := connect(t)
	out := filepath.Join(t.TempDir(), "logs.zip")

	// Without CarPlay
	if err := c.SaveLogs(t.Context(), out, "0.1.0", api.Reporter{}); err != nil {
		t.Fatal(err)
	}
	z := readZip(t, out)
	if len(z) != 1 || !strings.Contains(z["info.txt"], "carplay: not installed") || !strings.Contains(z["info.txt"], "installer: 0.1.0") {
		t.Fatalf("%v", z)
	}

	install(t, c, "1.0.0")
	useCar(t, u)
	put(t, u, dataPath+"carplayd.log", privateLog)
	// The name is only known from the other file.
	put(t, u, dataPath+"app.log", "connected to Zeynep's \"big\" Phone\n")
	put(t, u, dataPath+"carplay.conf", "wired=1\nssid=My Home\npassphrase=Super Secret 1\n")
	put(t, u, dataPath+"core.1234", "memory")
	put(t, u, "fake/compat.txt", "@ok|ap|ssid=\"Zeynep\" 11:22:33:44:55:66\n")
	if c.maxLog != 5<<20 {
		t.Errorf("limit is %d", c.maxLog)
	}
	c.maxLog = 200 << 10
	line := strings.Repeat("x", 99) + "\n"
	big := "FIRST name=\"cut\n" + strings.Repeat(line, c.maxLog/100+500) + "LAST\n"
	put(t, u, dataPath+"app.old.log", big)
	put(t, u, "tmp/entry-carplay-service.log", "service log\n")

	rec := &recorder{}
	if err := c.SaveLogs(t.Context(), out, "0.1.0", rec.reporter()); err != nil {
		t.Fatal(err)
	}
	z = readZip(t, out)
	for _, n := range []string{"app.log", "app.old.log", "carplayd.log", "entry-carplay-service.log", "carplay.conf", "compat.txt", "info.txt"} {
		if z[n] == "" {
			t.Errorf("%s is missing", n)
		}
	}
	if len(z) != 7 {
		t.Errorf("%d files", len(z))
	}
	for n, text := range z {
		for _, p := range append([]string{"My Home", "pairing\x00"}, privateParts...) {
			if strings.Contains(text, p) {
				t.Errorf("%s has %q", n, p)
			}
		}
	}
	old := z["app.old.log"]
	if len(old) > c.maxLog || len(old) < c.maxLog-2048 || !strings.HasSuffix(old, "LAST\n") || !strings.HasPrefix(old, line) {
		t.Errorf("wrong part of the large file: %d bytes", len(old))
	}
	for _, p := range []string{"carplay: 1.0.0", "firmware: 202402191339", "armv7l", "carplayd.old.log: not on the unit", "app.old.log: only the last part"} {
		if !strings.Contains(z["info.txt"], p) {
			t.Errorf("info.txt has no %q", p)
		}
	}
	if rec.path() != "logs:running logs:done" {
		t.Errorf("steps: %s", rec.path())
	}

	if err := c.SaveLogs(t.Context(), filepath.Join(t.TempDir(), "no", "dir.zip"), "1", api.Reporter{}); err == nil {
		t.Error("no error for a missing folder")
	}
	if e, _ := os.ReadDir(filepath.Dir(out)); len(e) != 1 {
		t.Errorf("temporary files: %v", e)
	}
}
