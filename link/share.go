package main

import (
	"context"
	"crypto/rand"
	"errors"
	"fmt"
	"io/fs"
	"net"
	"strings"
	"sync"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/tailcfg"
	"tailscale.com/types/key"
	"tailscale.com/types/logger"
)

const (
	mostViewers  = 8
	mostAsking   = 4
	askAgain     = 30 * time.Second // After a refusal.
	mostArrivals = 30               // Unknown viewers per minute, before their connection is set up.
)

// shareState is a file that only this user can read. The code stays the same as long as it exists.
type shareState struct {
	Key          key.NodePrivate      `json:"key"`
	PresharedKey tailcat.PresharedKey `json:"preshared_key"`
	VideoKey     []byte               `json:"video_key"`
	Address      tailcat.Addr         `json:"address"`
	Friends      []friend             `json:"friends"`
}

type friend struct {
	ID   string `json:"id"`
	Name string `json:"name"`
}

func newShareState() shareState {
	s := shareState{Key: key.NewNode(), PresharedKey: tailcat.NewPresharedKey(), VideoKey: make([]byte, 32)}
	rand.Read(s.VideoKey)
	return s
}

type sharer struct {
	server *tailcat.Server
	path   string // Of the state. Tests leave it empty.
	name   string
	port   int // Where cloudy-host listens.
	say    func(format string, arguments ...any)

	mu       sync.Mutex
	state    shareState
	sessions map[key.NodePublic]*session
	refused  map[key.NodePublic]time.Time
	arrivals []time.Time
}

// session is one connected viewer. A second connection of the same viewer replaces it.
type session struct {
	control  *control
	name     string
	approved bool
	decided  bool
	decision chan bool
	video    net.Conn
	done     chan struct{} // This side ended it.
	gone     chan struct{} // The viewer did.
	once     sync.Once
}

func (s *session) end() {
	s.once.Do(func() {
		close(s.done)
		s.control.Close()
	})
}

func newSharer(state shareState, path, name string, port int, say func(string, ...any)) *sharer {
	s := &sharer{path: path, name: name, port: port, say: say, state: state,
		sessions: map[key.NodePublic]*session{}, refused: map[key.NodePublic]time.Time{}}
	s.server = &tailcat.Server{
		Key: state.Key, PresharedKey: state.PresharedKey, Region: savedRelay(state.Address),
		Logf: logger.Discard, AllowClient: s.admit, OnTCP: s.onTCP, OnUDP: s.onUDP,
	}
	return s
}

// savedRelay is the relay that friends know from the code. Tailcat's own list of relays depends on
// where this PC is, so after a move it may not have this one. A new code has none yet.
func savedRelay(address tailcat.Addr) *tailcfg.DERPRegion {
	info, err := tailcat.ParseAddr(address)
	if err != nil || len(info.Region) == 0 {
		return nil
	}
	return info.Region[0]
}

func (s *sharer) start(ctx context.Context) error {
	if err := s.server.StartContext(ctx); err != nil {
		return err
	}
	address := s.server.TailcatAddr()
	s.mu.Lock()
	defer s.mu.Unlock()
	s.state.Address = address
	return s.save()
}

func (s *sharer) save() error {
	if s.path == "" {
		return nil
	}
	return saveJSON(s.path, s.state)
}

func (s *sharer) isFriend(k key.NodePublic) bool {
	for _, f := range s.state.Friends {
		if f.ID == id(k) {
			return true
		}
	}
	return false
}

// admit only limits how many strangers can knock. Without the code's secret, a stranger gets no
// further than this.
func (s *sharer) admit(k key.NodePublic) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.isFriend(k) {
		return true
	}
	now := time.Now()
	for len(s.arrivals) > 0 && now.Sub(s.arrivals[0]) > time.Minute {
		s.arrivals = s.arrivals[1:]
	}
	if len(s.arrivals) >= mostArrivals || now.Sub(s.refused[k]) < askAgain {
		return false
	}
	s.arrivals = append(s.arrivals, now)
	return true
}

func (s *sharer) onTCP(port uint16) func(net.Conn) {
	if port != controlPort {
		return nil
	}
	return s.serve
}

func (s *sharer) serve(c net.Conn) {
	defer c.Close()
	viewer, ok := s.server.PeerKey(c.RemoteAddr())
	if !ok {
		return
	}
	me := &session{control: newControl(c), decision: make(chan bool, 1), done: make(chan struct{}), gone: make(chan struct{})}
	defer me.end()
	s.mu.Lock()
	known, asking, watching := s.isFriend(viewer), 0, 0
	for k, other := range s.sessions {
		if k == viewer {
			continue
		} else if other.approved {
			watching++
		} else {
			asking++
		}
	}
	if (known && watching >= mostViewers) || (!known && (asking >= mostAsking || time.Since(s.refused[viewer]) < askAgain)) {
		s.mu.Unlock()
		me.control.send(message{Refused: true})
		time.Sleep(time.Second)
		return
	}
	old := s.sessions[viewer]
	s.sessions[viewer] = me
	s.mu.Unlock()
	if old != nil {
		old.end()
	}
	announced := false
	defer func() {
		s.mu.Lock()
		current := s.sessions[viewer] == me
		if current {
			delete(s.sessions, viewer)
		}
		video := me.video
		s.mu.Unlock()
		if video != nil {
			video.Close()
		}
		if current && announced {
			s.say("Gone: %s", id(viewer))
		}
	}()

	name, number, err := me.control.greetViewer(s.state.Key.Public(), viewer, s.name)
	if err != nil {
		return
	}
	go me.control.keepAlive(me.done)
	go me.listen()
	if !known {
		announced = true
		s.say("Asks: %s %s %s", id(viewer), number, name)
		if !me.wait() {
			return
		}
	}
	s.mu.Lock()
	// The user can remove a friend at any moment, so look again while nothing can change.
	if s.sessions[viewer] != me || !s.isFriend(viewer) {
		s.mu.Unlock()
		return
	}
	me.approved, me.decided, me.name = true, true, name
	s.rename(viewer, name)
	s.mu.Unlock()
	announced = true
	if me.control.send(message{Approved: true, Key: s.state.VideoKey}) != nil {
		return
	}
	<-me.gone
}

// wait returns whether the user let the viewer in, before either gave up.
func (s *session) wait() bool {
	select {
	case yes := <-s.decision:
		if !yes {
			s.control.send(message{Refused: true})
			time.Sleep(time.Second) // So that the message arrives before the connection ends.
		}
		return yes
	case <-s.gone:
	case <-s.done:
	case <-time.After(askingFor):
	}
	return false
}

// listen notices when the viewer is gone. Nothing else reads the connection.
func (s *session) listen() {
	defer close(s.gone)
	for {
		if _, err := s.control.receive(aliveFor); err != nil {
			return
		}
	}
}

func (s *sharer) rename(viewer key.NodePublic, name string) {
	for i, f := range s.state.Friends {
		if f.ID == id(viewer) && name != "" && f.Name != name {
			s.state.Friends[i].Name = name
			s.save() // Only the next start would miss it.
		}
	}
}

func (s *sharer) onUDP(port uint16) func(tailcat.ConnPacketConn) {
	if port != videoPort {
		return nil
	}
	return func(tunnel tailcat.ConnPacketConn) {
		defer tunnel.Close()
		viewer, ok := s.server.PeerKey(tunnel.RemoteAddr())
		if !ok {
			return
		}
		local, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: s.port})
		if err != nil {
			return
		}
		defer local.Close()
		s.mu.Lock()
		me := s.sessions[viewer]
		if me == nil || !me.approved {
			s.mu.Unlock()
			return
		}
		old := me.video
		me.video = tunnel
		s.mu.Unlock()
		if old != nil {
			old.Close()
		}
		s.say("Friend: %s %d %s", id(viewer), local.LocalAddr().(*net.UDPAddr).Port, me.name)
		carry(tunnel, local.Read, func(b []byte) { local.Write(b) })
	}
}

// command does what the app asks for on standard input.
func (s *sharer) command(line string) error {
	verb, who, _ := strings.Cut(line, " ")
	var viewer key.NodePublic
	if err := viewer.UnmarshalText([]byte("nodekey:" + who)); err != nil {
		return fmt.Errorf("unknown command")
	}
	s.mu.Lock()
	me := s.sessions[viewer]
	switch verb {
	case "allow":
		if me == nil || me.decided {
			s.mu.Unlock()
			return nil // They gave up meanwhile. They have to ask again.
		}
		if !s.isFriend(viewer) {
			s.state.Friends = append(s.state.Friends, friend{ID: id(viewer), Name: "A friend"})
		}
		err := s.save()
		me.decided = true
		me.decision <- true
		s.mu.Unlock()
		return err
	case "decline":
		s.refused[viewer] = time.Now()
		if me != nil && !me.decided {
			me.decided = true
			me.decision <- false
		}
		s.mu.Unlock()
		return nil
	case "remove":
		s.refused[viewer] = time.Now()
		kept := s.state.Friends[:0]
		for _, f := range s.state.Friends {
			if f.ID != id(viewer) {
				kept = append(kept, f)
			}
		}
		s.state.Friends = kept
		err := s.save()
		var video net.Conn
		if me != nil {
			me.approved = false
			video = me.video
		}
		s.mu.Unlock()
		if video != nil {
			video.Close() // The picture stops before anything else.
		}
		if me != nil {
			me.control.send(message{Refused: true})
			time.AfterFunc(time.Second, func() {
				me.end()
				s.server.DisconnectClient(viewer)
			})
		}
		return err
	}
	s.mu.Unlock()
	return fmt.Errorf("unknown command")
}

func loadShareState(path string, fresh bool) (shareState, error) {
	var state shareState
	err := loadJSON(path, &state)
	if errors.Is(err, fs.ErrNotExist) {
		return newShareState(), nil
	} else if err != nil {
		return state, fmt.Errorf("can't read %s: %w", path, err)
	}
	if fresh || len(state.VideoKey) != 32 || state.Key.IsZero() {
		friends := state.Friends
		state = newShareState()
		state.Friends = friends // They still need the new code.
	}
	return state, nil
}
