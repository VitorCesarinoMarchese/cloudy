package main

import (
	"bufio"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"time"
	"unicode"

	"tailscale.com/types/key"
)

const (
	controlPort = 1 // TCP: who is there, and whether they may watch.
	videoPort   = 2 // UDP: the packets of cloudy-host and cloudy-client.

	version       = 1
	nameLetters   = 32
	handshakeTime = 10 * time.Second
	aliveEvery    = 2 * time.Second
	aliveFor      = 8 * time.Second
	askingFor     = 5 * time.Minute
)

// message is one line of JSON on the control connection. Each side sends its first two in turn:
// the sharer commits to a number, the viewer sends one, and the sharer reveals its own. Neither
// can then choose what both screens show, not even someone between them.
type message struct {
	Version  int    `json:"version,omitempty"`
	Commit   string `json:"commit,omitempty"`
	Nonce    string `json:"nonce,omitempty"`
	Name     string `json:"name,omitempty"`
	Approved bool   `json:"approved,omitempty"`
	Key      []byte `json:"key,omitempty"`     // Opens the video. Only sent to approved viewers.
	Refused  bool   `json:"refused,omitempty"` // Ends it, and the viewer does not try again.
}

type control struct {
	net.Conn
	lines *bufio.Reader
	write sync.Mutex
}

func newControl(c net.Conn) *control {
	return &control{Conn: c, lines: bufio.NewReaderSize(c, 1024)}
}

func (c *control) send(m message) error {
	line, err := json.Marshal(m)
	if err != nil {
		return err
	}
	c.write.Lock()
	defer c.write.Unlock()
	c.SetWriteDeadline(time.Now().Add(aliveFor))
	_, err = c.Write(append(line, '\n'))
	return err
}

func (c *control) receive(patience time.Duration) (m message, err error) {
	c.SetReadDeadline(time.Now().Add(patience))
	line, err := c.lines.ReadSlice('\n') // Fails on a line that is longer than the buffer.
	if err != nil {
		return m, err
	}
	return m, json.Unmarshal(line, &m)
}

// keepAlive tells the other side that this one is still there, until done closes.
func (c *control) keepAlive(done <-chan struct{}) {
	for {
		select {
		case <-done:
			return
		case <-time.After(aliveEvery):
			if c.send(message{}) != nil {
				return
			}
		}
	}
}

func newNonce() string {
	var b [16]byte
	rand.Read(b[:])
	return hex.EncodeToString(b[:])
}

func commitment(nonce string) string {
	sum := sha256.Sum256([]byte("cloudy commitment " + nonce))
	return hex.EncodeToString(sum[:])
}

// number is what both people compare. It covers both identities, so it differs if someone
// replaced the code on its way or used it first.
func number(sharer, viewer key.NodePublic, sharerNonce, viewerNonce string) string {
	sum := sha256.Sum256([]byte(strings.Join([]string{"cloudy number", id(sharer), id(viewer), sharerNonce, viewerNonce}, " ")))
	n := binary.BigEndian.Uint64(sum[:]) % 1_000_000
	return fmt.Sprintf("%03d %03d", n/1000, n%1000)
}

var errVersion = errors.New("You need the same version of Cloudy as your friend. Update both.")

func (c *control) greetViewer(sharer, viewer key.NodePublic, own string) (theirs, number_ string, err error) {
	nonce := newNonce()
	if err = c.send(message{Version: version, Commit: commitment(nonce), Name: own}); err != nil {
		return
	}
	m, err := c.receive(handshakeTime)
	if err != nil {
		return
	}
	if m.Version != version || len(m.Nonce) != 32 {
		return "", "", errVersion
	}
	err = c.send(message{Nonce: nonce})
	return clean(m.Name), number(sharer, viewer, nonce, m.Nonce), err
}

func (c *control) greetSharer(sharer, viewer key.NodePublic, own string) (theirs, number_ string, err error) {
	first, err := c.receive(handshakeTime)
	if err != nil {
		return
	}
	if first.Refused {
		return "", "", errRefused
	}
	if first.Version != version {
		return "", "", errVersion
	}
	nonce := newNonce()
	if err = c.send(message{Version: version, Nonce: nonce, Name: own}); err != nil {
		return
	}
	second, err := c.receive(handshakeTime)
	if err != nil {
		return
	}
	if commitment(second.Nonce) != first.Commit {
		return "", "", errors.New("the other side changed its number")
	}
	return clean(first.Name), number(sharer, viewer, second.Nonce, nonce), nil
}

func id(k key.NodePublic) string { return strings.TrimPrefix(k.String(), "nodekey:") }

// clean makes one short line without invisible characters, which could disguise a name.
func clean(name string) string {
	var out []rune
	for _, r := range name {
		if unicode.IsControl(r) || unicode.Is(unicode.Cf, r) || r == '\u2028' || r == '\u2029' || r == unicode.ReplacementChar {
			continue
		}
		if out = append(out, r); len(out) == nameLetters {
			break
		}
	}
	return strings.TrimSpace(string(out))
}

// carry moves packets between a local program and the tunnel until the tunnel ends. A packet that
// does not fit in the tunnel goes in two parts. The two bytes in front say which part this is, and
// which packet it belongs to.
func carry(tunnel net.Conn, read func([]byte) (int, error), write func([]byte)) {
	go func() {
		var number byte
		in, out := make([]byte, 2048), make([]byte, 0, 2048)
		for {
			n, err := read(in)
			if errors.Is(err, net.ErrClosed) || errors.Is(err, io.EOF) {
				return
			} else if err != nil { // The program is not listening yet.
				time.Sleep(5 * time.Millisecond)
				continue
			}
			number++
			parts := [][]byte{in[:n]}
			if n+2 > largest {
				parts = [][]byte{in[:n/2], in[n/2 : n]}
			}
			for i, part := range parts {
				kind := byte(0)
				if len(parts) == 2 {
					kind = byte(i + 1)
				}
				if _, err := tunnel.Write(append(append(out[:0], kind, number), part...)); errors.Is(err, net.ErrClosed) {
					return
				}
			}
		}
	}()
	type half struct {
		kind byte
		data []byte
	}
	var halves [256]half
	in := make([]byte, 2048)
	for {
		n, err := tunnel.Read(in)
		if err != nil {
			return
		}
		if n < 3 {
			continue
		}
		kind, other, data := in[0], &halves[in[1]], in[2:n]
		switch kind {
		case 0:
			write(data)
		case 1, 2:
			if other.kind == 0 || other.kind == kind {
				*other = half{kind, append([]byte(nil), data...)}
				continue
			}
			if kind == 2 {
				write(append(other.data, data...))
			} else {
				write(append(append([]byte(nil), data...), other.data...))
			}
			*other = half{}
		}
	}
}
