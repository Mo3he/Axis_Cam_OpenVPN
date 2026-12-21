package main

import (
	"net"
	"testing"
	"time"
)

func TestKeepAliveInterval(t *testing.T) {
	for in, want := range map[string]time.Duration{
		"": 0, "0": 0, "-5": 0, "x": 0, "1.5": 0, "30": 30 * time.Minute, "1440": 24 * time.Hour, "99999": 24 * time.Hour,
	} {
		if got := keepAliveInterval(in); got != want {
			t.Errorf("%q: %v, want %v", in, got, want)
		}
	}
}

func TestKeepAliveTarget(t *testing.T) {
	for _, c := range []struct{ dns, gateway, want string }{
		{"10.0.0.53", "10.0.0.1", "10.0.0.53:53"},
		{"", "10.0.0.1", "10.0.0.1:53"},
		{"fd00::1", "10.0.0.1", "10.0.0.1:53"},
		{"", "0.0.0.0", ""},
		{"", "", ""},
	} {
		got, ok := keepAliveTarget(c.dns, c.gateway)
		if ok != (c.want != "") || (ok && got.String() != c.want) {
			t.Errorf("%+v: %v %v", c, got, ok)
		}
	}
}

func TestKeepAliveSendsUntilStopped(t *testing.T) {
	pc, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer pc.Close() //nolint:errcheck
	stop, done := make(chan struct{}), make(chan struct{})
	go func() {
		keepAlive(func() (net.Conn, error) { return net.Dial("udp", pc.LocalAddr().String()) }, 10*time.Millisecond, stop)
		close(done)
	}()
	buf := make([]byte, 100)
	for range 3 {
		_ = pc.SetReadDeadline(time.Now().Add(5 * time.Second))
		n, _, err := pc.ReadFrom(buf)
		if err != nil || string(buf[:n]) != string(keepAliveQuery) {
			t.Fatalf("%q %v", buf[:n], err)
		}
	}
	close(stop)
	select {
	case <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("still running after stop")
	}
}
