//go:build !windows

package unit

import (
	"os/exec"
	"syscall"
)

const errRefused = syscall.ECONNREFUSED

func hideWindow(*exec.Cmd) {}
