package main

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"net"
	"strings"
	"testing"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/envknob"
	"tailscale.com/tailcfg"
	"tailscale.com/tstest/integration"
	"tailscale.com/types/key"
	"tailscale.com/types/logger"
	"tailscale.com/wgengine/magicsock"
)

// events collects what a side would print.
type events chan string

func (e events) say(format string, arguments ...any) {
	e <- strings.TrimSpace(fmt.Sprintf(format, arguments...))
}

// next returns the rest of the next line with this start, and skips others.
func (e events) next(t *testing.T, start string) string {
	t.Helper()
	timeout := time.After(25 * time.Second)
	for {
		select {
		case line := <-e:
			if rest, ok := strings.CutPrefix(line, start); ok {
				return strings.TrimSpace(rest)
			}
		case <-timeout:
			t.Fatalf("no %q", start)
		}
	}
}

func (e events) never(t *testing.T, start string, during time.Duration) {
	t.Helper()
	timeout := time.After(during)
	for {
		select {
		case line := <-e:
			if strings.HasPrefix(line, start) {
				t.Fatalf("unexpected %q", line)
			}
		case <-timeout:
			return
		}
	}
}

// relay is a relay on this computer, so the tests need no internet.
func relay(t *testing.T) *tailcfg.DERPRegion {
	return integration.RunDERPAndSTUN(t, logger.Discard, "127.0.0.1").Regions[1]
}

type side struct {
	*sharer
	events
	host *net.UDPConn // In place of cloudy-host. Sends everything back.
}

func share(t *testing.T, region *tailcfg.DERPRegion, state shareState) side {
	t.Helper()
	host, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { host.Close() })
	go func() {
		b := make([]byte, 2048)
		for {
			n, from, err := host.ReadFromUDP(b)
			if err != nil {
				return
			}
			host.WriteToUDP(b[:n], from)
		}
	}()
	e := make(events, 100)
	s := newSharer(state, "", "Alex", host.LocalAddr().(*net.UDPAddr).Port, e.say)
	s.server.Region = region
	if err := s.start(t.Context()); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.server.Close() })
	return side{s, e, host}
}

type viewing struct {
	*watcher
	events
	ended chan error
	stop  func()
}

func watch(t *testing.T, address tailcat.Addr, k key.NodePrivate) viewing {
	t.Helper()
	e := make(events, 100)
	w, err := newWatcher(address, k, "nina\u202e", func(videoKey []byte) error {
		e.say("Key: %x", videoKey)
		return nil
	}, e.say)
	if err != nil {
		t.Fatal(err)
	}
	ctx, stop := context.WithCancel(t.Context())
	ended := make(chan error, 1)
	go func() { ended <- w.run(ctx) }()
	t.Cleanup(stop)
	return viewing{w, e, ended, stop}
}

func (v viewing) refused(t *testing.T) {
	t.Helper()
	select {
	case err := <-v.ended:
		if !errors.Is(err, errRefused) {
			t.Fatalf("ended with %v", err)
		}
	case <-time.After(10 * time.Second):
		t.Fatal("the viewer kept trying")
	}
}

// echo sends packets through the tunnel to the host, and checks what comes back.
func echo(t *testing.T, port string, sizes ...int) {
	t.Helper()
	c, err := net.Dial("udp4", "127.0.0.1:"+port)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	in := make([]byte, 2048)
	for _, size := range sizes {
		out := bytes.Repeat([]byte{byte(size)}, size)
		ok := false
		for range 20 {
			c.Write(out)
			c.SetReadDeadline(time.Now().Add(500 * time.Millisecond))
			if n, err := c.Read(in); err == nil && bytes.Equal(in[:n], out) {
				ok = true
				break
			}
		}
		if !ok {
			t.Fatalf("%d bytes did not come back", size)
		}
	}
}

func TestFriend(t *testing.T) {
	region := relay(t)
	discarded := magicsock.RelayDiscarded.Load()
	s := share(t, region, newShareState())
	viewer := key.NewNode()
	v := watch(t, s.state.Address, viewer)

	asks := s.next(t, "Asks: ")
	// Without each other's addresses, two PCs behind firewalls find no direct path.
	if magicsock.RelayDiscarded.Load() != discarded {
		t.Fatal("the relay rule discarded a message that helps to connect")
	}
	if want := id(viewer.Public()) + " " + v.next(t, "Number:") + " nina"; asks != want {
		t.Fatalf("sharer sees %q, viewer %q", asks, want)
	}
	v.never(t, "Key:", time.Second) // Nothing before the sharer agrees.
	if err := s.command("allow " + id(viewer.Public())); err != nil {
		t.Fatal(err)
	}
	if got := v.next(t, "Key:"); got != fmt.Sprintf("%x", s.state.VideoKey) {
		t.Fatal("wrong key")
	}
	port := v.next(t, "Ready:")
	echo(t, port, 30, largest-2, largest-1, 1248)
	if joined := s.next(t, "Friend: "); !strings.HasPrefix(joined, id(viewer.Public())) || !strings.HasSuffix(joined, " nina") {
		t.Fatalf("joined as %q", joined)
	}

	// The next time, nobody has to agree. The same code still works after a restart.
	v.stop()
	s.next(t, "Gone: ")
	s.server.Close()
	again := share(t, region, s.state)
	if again.state.Address != s.state.Address {
		t.Fatal("the code changed")
	}
	v = watch(t, again.state.Address, viewer)
	port = v.next(t, "Ready:")
	echo(t, port, 1248)

	// Removing a friend ends the video at once, and they have to ask again.
	if err := again.command("remove " + id(viewer.Public())); err != nil {
		t.Fatal(err)
	}
	v.refused(t)
	if len(again.state.Friends) != 0 {
		t.Fatal("still a friend")
	}
	c, _ := net.Dial("udp4", "127.0.0.1:"+port)
	c.Write(make([]byte, 100))
	c.SetReadDeadline(time.Now().Add(500 * time.Millisecond))
	if _, err := c.Read(make([]byte, 100)); err == nil {
		t.Fatal("a removed friend still gets video")
	}
}

func TestStranger(t *testing.T) {
	region := relay(t)
	s := share(t, region, newShareState())
	v := watch(t, s.state.Address, key.NewNode())
	who, _, _ := strings.Cut(s.next(t, "Asks: "), " ")
	if err := s.command("decline " + who); err != nil {
		t.Fatal(err)
	}
	v.refused(t)
	if len(s.state.Friends) != 0 {
		t.Fatal("a declined viewer became a friend")
	}

	// An approved viewer is let in at the same time as a stranger who skips the question.
	stranger := &tailcat.Client{Server: s.state.Address, Logf: logger.Discard}
	defer stranger.Close()
	c, err := stranger.DialUDPPort(t.Context(), videoPort)
	if err != nil {
		t.Fatal(err)
	}
	for range 10 {
		c.Write(make([]byte, 100))
		time.Sleep(100 * time.Millisecond)
	}
	c.SetReadDeadline(time.Now().Add(500 * time.Millisecond))
	if _, err := c.Read(make([]byte, 100)); err == nil {
		t.Fatal("a stranger reached cloudy-host")
	}

	// Without the secret in the code, knowing who shares is not enough.
	info, _ := tailcat.ParseAddr(s.state.Address)
	info.PresharedKey = tailcat.NewPresharedKey()
	v = watch(t, info.Addr(), key.NewNode())
	s.never(t, "Asks: ", 4*time.Second)
}

func TestSameRelayAfterAMove(t *testing.T) {
	first := share(t, relay(t), newShareState())
	first.server.Close()
	again := newSharer(first.state, "", "", 1, t.Logf)
	defer again.server.Close()
	again.server.DERPMapURL = "http://127.0.0.1:1/" // Another place has another list.
	if err := again.start(t.Context()); err != nil {
		t.Fatal(err)
	}
	if again.state.Address != first.state.Address {
		t.Fatal("friends would need a new code")
	}
	if savedRelay(newShareState().Address) != nil {
		t.Fatal("a new code has a relay before one was chosen")
	}
}

func TestNewCode(t *testing.T) {
	old := newShareState()
	old.Friends = []friend{{ID: "a", Name: "Nina"}}
	path := t.TempDir() + "/link.json"
	if err := saveJSON(path, old); err != nil {
		t.Fatal(err)
	}
	same, err := loadShareState(path, false)
	if err != nil || same.Key.Public() != old.Key.Public() || same.PresharedKey != old.PresharedKey {
		t.Fatalf("the code did not stay the same: %v", err)
	}
	fresh, err := loadShareState(path, true)
	if err != nil || fresh.Key.Public() == old.Key.Public() || bytes.Equal(fresh.VideoKey, old.VideoKey) || len(fresh.Friends) != 1 {
		t.Fatalf("the code did not change: %v", err)
	}
}

func TestTurnedAwayAtTheDoor(t *testing.T) {
	sharer, viewer := net.Pipe()
	go newControl(sharer).send(message{Refused: true})
	k := key.NewNode().Public()
	if _, _, err := newControl(viewer).greetSharer(k, k, ""); !errors.Is(err, errRefused) {
		t.Fatalf("ended with %v", err)
	}
}

// With no direct path, both sides find each other, but no data may leave.
func TestNeverUsesARelay(t *testing.T) {
	envknob.Setenv("TS_DEBUG_ALWAYS_USE_DERP", "true")
	defer envknob.Setenv("TS_DEBUG_ALWAYS_USE_DERP", "")
	region := relay(t)
	state := newShareState()
	viewer := key.NewNode()
	state.Friends = []friend{{ID: id(viewer.Public()), Name: "nina"}}
	s := share(t, region, state)
	v := watch(t, s.state.Address, viewer)
	for {
		line := <-v.events
		if line == "Not direct." {
			break
		}
		t.Logf("viewer: %s", line)
	}

	// Even a program that ignores this and sends anyway gets nothing through.
	discarded := magicsock.RelayDiscarded.Load()
	pushy := &tailcat.Client{Server: s.state.Address, Key: viewer, Logf: logger.Discard}
	defer pushy.Close()
	c, err := pushy.DialUDPPort(t.Context(), videoPort)
	if err != nil {
		t.Fatal(err)
	}
	for range 50 {
		c.Write(make([]byte, 1000))
		time.Sleep(20 * time.Millisecond)
	}
	if magicsock.RelayDiscarded.Load() == discarded {
		t.Fatal("nothing was discarded, so this test proves nothing")
	}
	if magicsock.RelaySetupSent.Load() == 0 {
		t.Fatal("the relay did not even carry the handshake")
	}
	s.never(t, "Friend: ", time.Second)
	v.never(t, "Ready:", time.Second)
}

func TestNamesAreOneCleanLine(t *testing.T) {
	for in, want := range map[string]string{
		" Ana\n Lima ": "Ana Lima", "a\u202eb\u200bc": "abc", strings.Repeat("é", 99): strings.Repeat("é", nameLetters), "\xff": "",
	} {
		if got := clean(in); got != want {
			t.Errorf("clean(%q) = %q", in, got)
		}
	}
}
