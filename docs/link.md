# Connect without an account

`cloudy-link` connects two copies of Cloudy over the internet, without an account or a Cloudy
server. It is what the app uses unless you choose Tailscale in **Settings**. It is a small Go
program around [Tailcat](https://github.com/tailscale/tailcat), Tailscale's connection code as a
library.

## No video through a relay

Two PCs behind home routers need a third computer to find each other. Tailscale's free relays do that here.
Normally they also carry the data when no direct path is found. Cloudy never lets them:

- [`direct-only.patch`](../link/direct-only.patch) changes the one place in Tailscale's code that
  sends to a relay. Only path discovery, WireGuard's handshake and Tailcat's request to connect may
  pass. Everything else is discarded. The same goes for relays that Tailscale users run themselves.
- The program does not build without the patch.
- `cloudy-link` only starts to carry packets once the path is direct. If none is found, the app
  says **No direct connection yet** and keeps trying.

Some routers give a connection another port if the other PC's first packet arrives too early, and then
neither side reaches the other. With [`open-first.patch`](../link/open-first.patch), each side first sends
a packet that travels only five hops. It opens the way out without reaching the other PC.

So on some networks two friends can't connect at all. That is the price of the rule. Both sides
behind strict company or mobile networks are the likely case, and IPv6 on both sides helps.

What Tailscale's relays can still see: the IP addresses of both PCs, when they connect, and the
public keys. Not the video, names, or the 6-digit number.

## Who can watch

1. The code holds the sharer's public key, a secret, and which relay to meet at. Without
   the secret, nobody gets an answer.
2. The first time, the sharer has to let the friend in. Both see the same 6-digit number, which the friend
   reads out in a call. Someone who got hold of the code has another number.
3. After that, the friend's key is known, and they are let in without a question until they are removed.

So a leaked code alone shows nothing to anyone. The number comes from both keys and a random value from each
side. Each side commits to its value before it sees the other's, so nobody can try numbers until one matches.

A declined person can't ask again for 30 seconds. At most four people can ask at once.
**Make a new code** replaces the keys and the relay, but keeps the friends who were let in. They need the new code
to find you.

Two layers encrypt the video: WireGuard between the PCs, and Cloudy's own
[session encryption](sessions.md), whose key is sent only to a friend who was let in.

## Run it by hand

The app does this for you. Needs Go 1.27.4 or newer and `patch`:

```sh
link/build.sh build-link       # Makes build-link/cloudy-link.
link/build.sh build-link test  # Runs the tests, which take about 40 seconds.
```

```sh
cloudy-link share link.json session.key 47100
cloudy-link watch viewer.key address.txt session.key
```

`share` writes the address for `address.txt` into `link.json`, and passes viewers on to a
`cloudy-host` that listens on `127.0.0.1:47100`. `watch` prints `Ready: PORT` once `cloudy-client`
can connect there. `allow ID`, `decline ID` and `remove ID` on standard input answer `Asks: ID NUMBER NAME`.
Both stop when their standard input closes.

Tailcat carries packets of up to 1,232 bytes and Cloudy's reach 1,248, so the larger ones travel in two parts.

## What has been tested

- The tests run both sides on one PC with a relay of their own: asking, declining, letting in, removing, coming back,
  a stranger who skips the question, a wrong secret, and a relay-only network, where nothing but setup messages left.
- Two copies of the app on one laptop with real mouse clicks: the same steps, and the sharer
  stopping and returning.
- Two PCs in one home, one of them with a firewall: 10 of 10 attempts were direct within about a second.
  Synthetic video at 30 FPS arrived without loss, and removing the viewer ended it at once.
- Two PCs on two networks, one of them behind a phone: 10 of 10 attempts were direct with IPv6, in about
  1.3 seconds. With IPv4 only, `open-first.patch` raised it from 2 of 5 to 12 of 12, in at most 2 seconds.
  Synthetic video at 30 FPS arrived without loss, and removing the viewer ended it.

Not tested yet: a friend's own PC, two phone networks, and Windows, where CI builds it
and runs its tests. Tailcat is new, and nobody independent has reviewed Cloudy's use of it.
