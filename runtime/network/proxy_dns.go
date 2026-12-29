package network

import (
	"context"
	"encoding/binary"
	"errors"
	"io"
	"net"
	"time"
)

type proxyDNSClientConn struct {
	net.Conn
	cancel context.CancelFunc
}

func (c *proxyDNSClientConn) Close() error {
	// A pipe deadline only interrupts local I/O, not the upstream reads.
	c.cancel()
	return c.Conn.Close()
}

// net.Resolver writes one TCP-framed query per connection. Keep the exchange
// local until a proxy tunnel returns a whole reply, not just a successful CONNECT.
func (d *Dialer) proxyDNSConn(ctx context.Context) net.Conn {
	client, server := net.Pipe()
	queryCtx, cancel := context.WithTimeout(ctx, 15*time.Second)
	go func() {
		defer cancel()
		defer server.Close()
		stop := context.AfterFunc(queryCtx, func() { _ = server.Close() })
		defer stop()
		query, err := readDNSFrame(server)
		if err != nil {
			return
		}
		if reply := d.proxyDNSQuery(queryCtx, query); reply != nil {
			_, _ = server.Write(reply)
		}
	}()
	return &proxyDNSClientConn{Conn: client, cancel: cancel}
}

func readDNSFrame(r io.Reader) ([]byte, error) {
	var size [2]byte
	if _, err := io.ReadFull(r, size[:]); err != nil {
		return nil, err
	}
	n := int(binary.BigEndian.Uint16(size[:]))
	if n < 12 {
		return nil, errors.New("short DNS header")
	}
	frame := make([]byte, n+2)
	copy(frame, size[:])
	_, err := io.ReadFull(r, frame[2:])
	return frame, err
}

func (d *Dialer) proxyDNSQuery(ctx context.Context, query []byte) []byte {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	type result struct {
		index int
		reply []byte
	}
	results := make(chan result, len(d.dns))
	start := int(d.proxyPreferred.Load())
	launch := func(i int) {
		go func() {
			results <- result{i, d.proxyDNSAttempt(ctx, d.dns[i], query)}
		}()
	}
	launch(start)
	// Give the last responding server a head start. A failed tunnel starts
	// the next attempt immediately; a slow one can still win the race.
	timer := time.NewTimer(250 * time.Millisecond)
	defer timer.Stop()
	pending := 1
	select {
	case <-ctx.Done():
		return nil
	case r := <-results:
		if r.reply != nil {
			return r.reply
		}
		pending--
	case <-timer.C:
	}
	for i := range d.dns {
		if i != start {
			launch(i)
			pending++
		}
	}
	for ; pending > 0; pending-- {
		select {
		case <-ctx.Done():
			return nil
		case r := <-results:
			if r.reply != nil {
				d.proxyPreferred.Store(uint64(r.index))
				return r.reply
			}
		}
	}
	return nil
}

func (d *Dialer) proxyDNSAttempt(ctx context.Context, server string, query []byte) []byte {
	conn, err := d.DialContext(ctx, "tcp", server)
	if err != nil {
		return nil
	}
	defer conn.Close()
	stop := context.AfterFunc(ctx, func() { _ = conn.Close() })
	defer stop()
	if _, err := conn.Write(query); err != nil {
		return nil
	}
	reply, err := readDNSFrame(conn)
	if err != nil || reply[4]&0x80 == 0 || binary.BigEndian.Uint16(reply[2:]) != binary.BigEndian.Uint16(query[2:]) {
		return nil
	}
	return reply
}
