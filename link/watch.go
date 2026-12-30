package main

import (
	"context"
	"errors"
	"net"
	"sync/atomic"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/ipn/ipnstate"
	"tailscale.com/types/key"
	"tailscale.com/types/logger"
)

const (
	findingFor = 10 * time.Second
	directFor  = 12 * time.Second
	pause      = 2 * time.Second
)

var errRefused = errors.New("Your friend didn't let you in.")

type watcher struct {
	address tailcat.Addr
	sharer  key.NodePublic
	key     key.NodePrivate
	name    string
	ready   func(videoKey []byte) error // Before the first packet.
	say     func(format string, arguments ...any)
	local   *net.UDPConn                // cloudy-client talks to this one, in every attempt.
	from    atomic.Pointer[net.UDPAddr] // Where cloudy-client is.
	tunnel  atomic.Pointer[net.Conn]
}

func newWatcher(address tailcat.Addr, k key.NodePrivate, name string, ready func([]byte) error, say func(string, ...any)) (*watcher, error) {
	info, err := tailcat.ParseAddr(address)
	if err != nil {
		return nil, errors.New("That code is damaged. Ask for a new one.")
	}
	local, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		return nil, err
	}
	return &watcher{address: address, sharer: info.ServerPublic.NodePublic, key: k, name: name, ready: ready, say: say, local: local}, nil
}

// run connects again and again, with new ports each time, until the friend refuses.
func (w *watcher) run(ctx context.Context) error {
	for ctx.Err() == nil {
		err := w.attempt(ctx)
		if errors.Is(err, errRefused) || errors.Is(err, errVersion) {
			return err
		}
		select {
		case <-ctx.Done():
		case <-time.After(pause):
		}
	}
	return ctx.Err()
}

// direct is false for both kinds of relay, and while nothing is known.
func direct(status *ipnstate.Status, to key.NodePublic) bool {
	if status == nil || status.Peer[to] == nil {
		return false
	}
	peer := status.Peer[to]
	return peer.CurAddr != "" && peer.PeerRelay == ""
}

func (w *watcher) attempt(ctx context.Context) error {
	client := &tailcat.Client{Server: w.address, Key: w.key, Logf: logger.Discard}
	defer client.Close()
	finding, cancel := context.WithTimeout(ctx, findingFor)
	_, err := client.Ping(finding)
	cancel()
	if err != nil {
		w.say("Not found.")
		return err
	}
	directing, cancel := context.WithTimeout(ctx, directFor)
	defer cancel()
	for {
		// Each one also makes both sides look for a direct path. The answer may come through the
		// relay even when there is one, so look at the path itself.
		one, cancel := context.WithTimeout(directing, time.Second)
		client.DiscoPing(one)
		cancel()
		if direct(client.Status(), w.sharer) {
			break
		}
		if directing.Err() != nil {
			w.say("Not direct.")
			return directing.Err()
		}
		time.Sleep(50 * time.Millisecond)
	}
	dialing, cancel := context.WithTimeout(ctx, handshakeTime)
	c, err := client.DialTCPPort(dialing, controlPort)
	cancel()
	if err != nil {
		w.say("Not found.")
		return err
	}
	talk := newControl(c)
	defer talk.Close()
	name, number, err := talk.greetSharer(w.sharer, w.key.Public(), w.name)
	if err != nil {
		return err
	}
	w.say("Host: %s", name)
	done := make(chan struct{})
	defer close(done)
	go talk.keepAlive(done)
	go func() {
		select {
		case <-ctx.Done():
			talk.Close()
		case <-done:
		}
	}()
	asked := time.AfterFunc(1500*time.Millisecond, func() { w.say("Number: %s", number) }) // Unless already a friend.
	defer asked.Stop()
	var video net.Conn
	defer func() {
		if video != nil {
			video.Close()
		}
	}()
	for {
		m, err := talk.receive(aliveFor)
		switch {
		case err != nil:
			w.say("Lost.")
			return err
		case m.Refused:
			return errRefused
		case m.Approved && video == nil:
			asked.Stop()
			if len(m.Key) != 32 {
				return errVersion
			}
			if err := w.ready(m.Key); err != nil {
				return err
			}
			if video, err = client.DialUDPPort(ctx, videoPort); err != nil {
				return err
			}
			w.say("Ready: %d", w.local.LocalAddr().(*net.UDPAddr).Port)
			go w.carry(video)
		}
	}
}

// carry serves cloudy-client. Its socket outlives each attempt, so only the reading of it has to
// stop when the tunnel does.
func (w *watcher) carry(tunnel net.Conn) {
	w.tunnel.Store(&tunnel)
	carry(tunnel, func(b []byte) (int, error) {
		n, from, err := w.local.ReadFromUDP(b)
		if current := w.tunnel.Load(); current != &tunnel {
			return 0, net.ErrClosed
		}
		if err == nil {
			w.from.Store(from)
		}
		return n, err
	}, func(b []byte) {
		if to := w.from.Load(); to != nil {
			w.local.WriteToUDP(b, to)
		}
	})
}
