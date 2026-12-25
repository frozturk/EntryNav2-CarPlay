//go:build !darwin && !linux && !windows

package unit

func bindToInterface(uintptr, *localIface) {}
