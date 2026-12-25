package unit

import "syscall"

const ipBoundIf = 25 // IP_BOUND_IF, netinet/in.h

func bindToInterface(fd uintptr, i *localIface) {
	_ = syscall.SetsockoptInt(int(fd), syscall.IPPROTO_IP, ipBoundIf, i.index)
}
