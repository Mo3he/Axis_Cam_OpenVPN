// Copyright (C) 2026  Mo3he
// SPDX-License-Identifier: AGPL-3.0-or-later

package main

import (
	"log/slog"
	"net"
	"net/netip"
	"os"
	"strconv"
	"strings"
	"time"
)

const maxKeepAliveMinutes = 1440

// keepAliveQuery is a DNS question for the address of "keepalive.invalid", a
// name that never exists. The answer does not matter: the packet is traffic
// through the tunnel, which is what an idle timeout looks at.
var keepAliveQuery = []byte("\x00\x01\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00" +
	"\x09keepalive\x07invalid\x00\x00\x01\x00\x01")

// keepAliveInterval reads a number of minutes. 0 (off) for anything invalid.
func keepAliveInterval(value string) time.Duration {
	value = strings.TrimSpace(value)
	if value == "" || value == "0" {
		return 0
	}
	minutes, err := strconv.Atoi(value)
	if err != nil || minutes < 1 {
		slog.Warn("keep-alive is off: the setting is not a number of minutes", "value", value)
		return 0
	}
	return time.Duration(min(minutes, maxKeepAliveMinutes)) * time.Minute
}

// keepAliveTarget is the first usable address: the DNS server the VPN pushed,
// else its gateway.
func keepAliveTarget(candidates ...string) (netip.AddrPort, bool) {
	for _, c := range candidates {
		if a, err := netip.ParseAddr(c); err == nil && a.Is4() && !a.IsUnspecified() {
			return netip.AddrPortFrom(a, 53), true
		}
	}
	return netip.AddrPort{}, false
}

// startKeepAlive sends a small DNS query through the tunnel every
// KEEPALIVE_MINUTES minutes (0 or unset: off), so that an idle timeout on the
// VPN server does not end the session of a camera nobody is viewing. The
// packet only goes into the tunnel. If the VPN pushes a public DNS server, the
// VPN server forwards it there; it holds nothing about the camera.
func (t *tunnel) startKeepAlive() {
	interval := keepAliveInterval(os.Getenv("KEEPALIVE_MINUTES"))
	if interval == 0 {
		return
	}
	target, ok := keepAliveTarget(os.Getenv("VPN_DNS"), os.Getenv("VPN_GATEWAY"))
	if !ok {
		slog.Warn("keep-alive is on, but the VPN server sent no DNS server or gateway to send it to; it stays off")
		return
	}
	slog.Info("keep-alive on", "every", interval.String(), "to", target.String())
	dial := func() (net.Conn, error) { return t.tnet.DialUDPAddrPort(netip.AddrPort{}, target) }
	t.wg.Add(1)
	go func() {
		defer t.wg.Done()
		keepAlive(dial, interval, t.stopCh)
	}()
}

func keepAlive(dial func() (net.Conn, error), interval time.Duration, stop <-chan struct{}) {
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-stop:
			return
		case <-ticker.C:
			conn, err := dial()
			if err == nil {
				_, err = conn.Write(keepAliveQuery)
				_ = conn.Close()
			}
			if err != nil {
				slog.Warn("keep-alive not sent", "err", err)
			}
		}
	}
}
