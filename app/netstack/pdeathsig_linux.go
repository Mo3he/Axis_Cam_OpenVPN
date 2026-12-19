// Copyright (C) 2026  Mo3he
// SPDX-License-Identifier: AGPL-3.0-or-later

//go:build linux

package main

import (
	"os"
	"syscall"
)

// exitWithParent asks the kernel to SIGTERM us when tun_probe (our parent) exits,
// and covers the race where it already has.
func exitWithParent() {
	_, _, _ = syscall.RawSyscall(syscall.SYS_PRCTL, syscall.PR_SET_PDEATHSIG, uintptr(syscall.SIGTERM), 0)
	if os.Getppid() == 1 {
		os.Exit(0)
	}
}
