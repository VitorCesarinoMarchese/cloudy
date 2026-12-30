// cloudy-link connects two copies of Cloudy without an account. It finds the other PC with
// Tailcat, and carries the packets of cloudy-host and cloudy-client. They only travel directly
// between the two PCs: direct-only.patch keeps all data off relays. See docs/link.md.
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/types/key"
)

const (
	usage   = "Usage: cloudy-link share STATE_FILE VIDEO_KEY_FILE HOST_PORT [--name-file PATH] [--new]\n       cloudy-link watch OWN_KEY_FILE ADDRESS_FILE VIDEO_KEY_FILE [--name-file PATH]"
	largest = tailcat.MaxUDPPayload
)

func main() {
	if err := run(os.Args[1:]); err != nil && !errors.Is(err, context.Canceled) {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(arguments []string) error {
	var plain []string
	name, fresh := "", false
	for i := 0; i < len(arguments); i++ {
		switch arguments[i] {
		case "--new":
			fresh = true
		case "--stop-on-eof": // Always on.
		case "--name-file":
			if i++; i == len(arguments) {
				return errors.New(usage)
			}
			text, err := os.ReadFile(arguments[i])
			if err != nil {
				return err
			}
			name = clean(string(text))
		default:
			plain = append(plain, arguments[i])
		}
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	var printing sync.Mutex
	say := func(format string, arguments ...any) {
		printing.Lock()
		defer printing.Unlock()
		fmt.Println(strings.TrimSpace(fmt.Sprintf(format, arguments...)))
	}
	switch {
	case len(plain) == 4 && plain[0] == "share":
		port, err := strconv.ParseUint(plain[3], 10, 16)
		if err != nil || port == 0 {
			return errors.New(usage)
		}
		state, err := loadShareState(plain[1], fresh)
		if err != nil {
			return err
		}
		if err := save(plain[2], state.VideoKey); err != nil {
			return err
		}
		s := newSharer(state, plain[1], name, int(port), say)
		starting, cancel := context.WithTimeout(ctx, 30*time.Second)
		err = s.start(starting)
		cancel()
		if err != nil {
			return offline(err)
		}
		defer s.server.Close()
		say("Online.")
		go commands(stop, func(line string) {
			if err := s.command(line); err != nil {
				say("Error: %v", err)
			}
		})
		<-ctx.Done()
		return nil
	case len(plain) == 4 && plain[0] == "watch":
		own, err := ownKey(plain[1])
		if err != nil {
			return err
		}
		address, err := os.ReadFile(plain[2])
		if err != nil {
			return err
		}
		ready := func(videoKey []byte) error { return save(plain[3], videoKey) }
		w, err := newWatcher(tailcat.Addr(strings.TrimSpace(string(address))), own, name, ready, say)
		if err != nil {
			return err
		}
		go commands(stop, func(string) {})
		return w.run(ctx)
	}
	return errors.New(usage)
}

func offline(err error) error {
	fmt.Fprintln(os.Stderr, err)
	return errors.New("Cloudy could not go online. Check your internet connection.")
}

// commands reads standard input, and stops the program when the app that holds it ends.
func commands(stop func(), do func(string)) {
	lines := bufio.NewScanner(os.Stdin)
	for lines.Scan() {
		do(lines.Text())
	}
	stop()
}

func ownKey(path string) (k key.NodePrivate, err error) {
	text, err := os.ReadFile(path)
	if errors.Is(err, fs.ErrNotExist) {
		k = key.NewNode()
		if text, err = k.MarshalText(); err == nil {
			err = save(path, text)
		}
		return k, err
	} else if err != nil {
		return k, err
	}
	return k, k.UnmarshalText(text)
}

func loadJSON(path string, value any) error {
	text, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	return json.Unmarshal(text, value)
}

func saveJSON(path string, value any) error {
	text, err := json.MarshalIndent(value, "", "  ")
	if err != nil {
		return err
	}
	return save(path, text)
}

// save replaces a file that only this user can read. A full disk or a crash in the middle must
// not cost the old contents. On Windows, the settings folder itself is private to the user.
func save(path string, contents []byte) error {
	file, err := os.CreateTemp(filepath.Dir(path), ".link-*") // Created with mode 0600.
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	_, err = file.Write(contents)
	if closed := file.Close(); err == nil {
		err = closed
	}
	if err != nil {
		return err
	}
	return os.Rename(file.Name(), path)
}
