//go:build !windows

package fakeunit

import (
	"os/exec"
	"syscall"
)

func ownGroup(c *exec.Cmd) { c.SysProcAttr = &syscall.SysProcAttr{Setpgid: true} }

func hangUp(group int) { _ = syscall.Kill(-group, syscall.SIGHUP) }

func groupAlive(group int) bool { return syscall.Kill(-group, 0) == nil }
