package fakeunit

import "os/exec"

func ownGroup(*exec.Cmd) {}

func hangUp(int) {}

func groupAlive(int) bool { return false }
