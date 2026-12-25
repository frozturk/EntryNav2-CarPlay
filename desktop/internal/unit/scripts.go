package unit

import (
	"embed"
	"fmt"
	"strings"
)

//go:embed scripts/*.sh
var scriptFiles embed.FS

// The uninstall script is a copy of scripts/deploy/uninstall.sh (a test compares them). It is used
// when the unit has no copy of its own.
var uninstallScript = script("uninstall")

// script reads an embedded script. Git on Windows can add carriage returns, which break sh.
func script(name string) string {
	b, err := scriptFiles.ReadFile("scripts/" + name + ".sh")
	if err != nil {
		panic(err)
	}
	return strings.ReplaceAll(string(b), "\r\n", "\n")
}

// shVar is a variable in front of a script. The value always comes from this program (constants and
// numbers), never from the user.
type shVar struct{ name, value string }

func remote(name string, vars ...shVar) string {
	var b strings.Builder
	b.WriteString(script("common"))
	for _, v := range vars {
		fmt.Fprintf(&b, "%s=%s\n", v.name, v.value)
	}
	b.WriteString(script(name))
	return b.String()
}
