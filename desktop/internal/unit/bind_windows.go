package unit

import (
	"math/bits"
	"syscall"
)

const ipUnicastIf = 31 // IP_UNICAST_IF, ws2ipdef.h. The index is in network byte order.

func bindToInterface(fd uintptr, i *localIface) {
	v := bits.ReverseBytes32(uint32(i.index))
	_ = syscall.SetsockoptInt(syscall.Handle(fd), syscall.IPPROTO_IP, ipUnicastIf, int(int32(v)))
}
