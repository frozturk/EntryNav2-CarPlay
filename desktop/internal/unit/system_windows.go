package unit

import (
	"os/exec"
	"syscall"
)

// errRefused is WSAECONNREFUSED. syscall.ECONNREFUSED has another value on Windows.
const errRefused = syscall.Errno(10061)

const createNoWindow = 0x08000000

// hideWindow stops a console window from flashing up.
func hideWindow(c *exec.Cmd) {
	c.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: createNoWindow}
}
