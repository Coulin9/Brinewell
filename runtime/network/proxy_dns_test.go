package network

import (
	"bufio"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"sync"
	"testing"
	"time"
)

func TestProxyDNSFailover(t *testing.T) {
	const cloudflare, ali = "1.1.1.1:53", "223.5.5.5:53"
	for _, tc := range []struct {
		name, scheme, first, second, blocked string
	}{
		{"cloudflare stalls", "socks5", cloudflare, ali, cloudflare},
		{"ali stalls", "http", ali, cloudflare, ali},
		{"both healthy", "socks5", cloudflare, ali, ""},
	} {
		t.Run(tc.name, func(t *testing.T) {
			ln := listenTCP(t)
			d := testDialer(t, tc.scheme+"://"+ln.Addr().String())
			d.dns = []string{tc.first, tc.second}
			var wg sync.WaitGroup
			var mu sync.Mutex
			counts := map[string]int{}
			wg.Go(func() {
				for {
					conn, err := ln.Accept()
					if err != nil {
						return
					}
					wg.Go(func() {
						defer conn.Close()
						_ = conn.SetDeadline(time.Now().Add(3 * time.Second))
						dest, err := serveProxyDNS(conn, tc.scheme, tc.blocked)
						if err != nil {
							t.Errorf("proxy serving %s: %v", dest, err)
						}
						mu.Lock()
						counts[dest]++
						mu.Unlock()
					})
				}
			})
			ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
			defer cancel()
			for _, name := range []string{"first.example.", "next.example."} {
				ips, err := d.Resolver().LookupIP(ctx, "ip4", name)
				if err != nil || len(ips) != 1 || !ips[0].Equal(net.IPv4(198, 51, 100, 42)) {
					t.Errorf("lookup %s = %v, %v", name, ips, err)
					break
				}
			}
			_ = ln.Close()
			wg.Wait()
			if tc.blocked == "" {
				if counts[tc.first] != 2 || len(counts) != 1 {
					t.Fatalf("healthy server should not need a fallback: %v", counts)
				}
			} else if counts[tc.first] != 1 || counts[tc.second] != 2 {
				t.Fatalf("expected one stalled query then sticky failover: %v", counts)
			}
		})
	}
}

func serveProxyDNS(conn net.Conn, scheme, blocked string) (string, error) {
	var dest string
	if scheme == "socks5" {
		cmd, address, err := acceptSOCKS(conn, false)
		if err != nil || cmd != 1 {
			return address, fmt.Errorf("SOCKS command %d: %v", cmd, err)
		}
		dest = address
		_, _ = conn.Write([]byte{5, 0, 0, 1, 127, 0, 0, 1, 0, 0})
	} else {
		req, err := http.ReadRequest(bufio.NewReader(conn))
		if err != nil {
			return "", err
		}
		dest = req.Host
		_, _ = io.WriteString(conn, "HTTP/1.1 200 OK\r\n\r\n")
	}
	query, err := readDNSFrame(conn)
	if err != nil {
		return dest, err
	}
	if dest == blocked {
		// A successful CONNECT and complete query, but no response. The
		// winning exchange must close this tunnel before our deadline.
		_, err = io.Copy(io.Discard, conn)
		return dest, err
	}
	reply, _ := testDNSReply(query[2:], net.IPv4(198, 51, 100, 42))
	_, err = conn.Write(append(binary.BigEndian.AppendUint16(nil, uint16(len(reply))), reply...))
	return dest, err
}

func TestProxyDNSCloseCancelsStalledTunnels(t *testing.T) {
	ln := listenTCP(t).(*net.TCPListener)
	d := testDialer(t, "http://"+ln.Addr().String())
	d.dns = []string{"192.0.2.1:53", "192.0.2.2:53"}
	client := d.proxyDNSConn(context.Background())
	defer client.Close()
	query := []byte{0, 17, 0, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1}
	if _, err := client.Write(query); err != nil {
		t.Fatal(err)
	}

	// Wait for both complete requests before starting the local read clock.
	deadline := time.Now().Add(2 * time.Second)
	_ = ln.SetDeadline(deadline)
	var tunnels []net.Conn
	for _, server := range d.dns {
		conn, err := ln.Accept()
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		_ = conn.SetDeadline(deadline)
		req, err := http.ReadRequest(bufio.NewReader(conn))
		if err != nil || req.Method != "CONNECT" || req.Host != server {
			t.Fatalf("expected CONNECT to %s, got %v, %v", server, req, err)
		}
		if _, err := io.WriteString(conn, "HTTP/1.1 200 OK\r\n\r\n"); err != nil {
			t.Fatal(err)
		}
		if _, err := readDNSFrame(conn); err != nil {
			t.Fatal(err)
		}
		tunnels = append(tunnels, conn)
	}

	if err := client.SetDeadline(time.Now().Add(350 * time.Millisecond)); err != nil {
		t.Fatal(err)
	}
	var b [1]byte
	if _, err := client.Read(b[:]); !errors.Is(err, os.ErrDeadlineExceeded) {
		t.Fatalf("expected local read timeout, got %v", err)
	}
	if err := client.Close(); err != nil {
		t.Fatal(err)
	}

	var wg sync.WaitGroup
	for _, conn := range tunnels {
		wg.Go(func() {
			_ = conn.SetReadDeadline(time.Now().Add(time.Second))
			var buf [1]byte
			if _, err := conn.Read(buf[:]); err != io.EOF {
				t.Errorf("expected tunnel EOF after client close, got %v", err)
			}
		})
	}
	wg.Wait()
}

func TestProxyDNSAllTunnelsRejected(t *testing.T) {
	ln := listenTCP(t)
	d := testDialer(t, "http://"+ln.Addr().String())
	d.dns = []string{"192.0.2.1:53", "192.0.2.2:53"}
	_ = ln.Close()
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	if _, err := d.Resolver().LookupIP(ctx, "ip4", "failed.example."); err == nil || ctx.Err() != nil {
		t.Fatalf("expected prompt failure when both tunnels fail, got %v", err)
	}
}
