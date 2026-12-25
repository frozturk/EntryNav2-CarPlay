package unit

import "syscall"

func bindToInterface(fd uintptr, i *localIface) {
	_ = syscall.SetsockoptString(int(fd), syscall.SOL_SOCKET, syscall.SO_BINDTODEVICE, i.name)
}
