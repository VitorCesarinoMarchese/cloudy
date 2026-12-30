# Plan: friends without Tailscale

**Status: a plan. None of this is built.** It is milestone 13. A test program exists for
the measurements below.

Today a friend must install Tailscale, make an account, accept a shared PC, and paste a code.
The goal is to install Cloudy, paste one code once, and from then on click a name in a list.

[iroh](https://docs.rs/crate/iroh/latest) would connect the two PCs. It finds a direct path
through home routers where it can. By itself it falls back to a relay, which rule 10 forbids for video.
[Tailcat](#tailcat) can do the same job.
Tailscale stays as a second way to connect.

## What changes for security

Tailscale is also a wall: only devices let into the network can send Cloudy anything. Without
it, anyone on the internet who learns a PC's iroh identity can try to connect. Cloudy has to do
the job of that wall itself.

The current code would not be good enough for that. It is one key for everybody, so whoever
gets a copy can watch, one friend cannot be removed without giving all others a new code, and a
stolen key opens recorded streams.

## Rules

1. **Each PC has its own identity.** An Ed25519 key pair, made on first use. The private half stays
   in a file only the user can read, like [the session key](sessions.md) today.
2. **A code adds one friend, once.** It holds the sharer's public identity and a random 128-bit
   secret. It stops working after one use or 24 hours. Because it names the identity to
   expect, nobody in between can pose as the sharer.
3. **The sharer approves each friend.** Both screens show the same few words, made from
   both identities. If they differ, someone else used or replaced the code. The name that a
   friend sends is only a suggestion.
4. **Strangers get nothing.** An identity that is not a friend is disconnected before Cloudy reads
   any of its data. The exception is one waiting request while a code is open.
5. **Nothing is shared by itself.** Sharing starts with a click and a choice of who can watch.
   The app always shows who is watching. Being a friend does not give access to the screen.
6. **Removing a friend works at once.** It ends their stream and does not affect others.
7. **Each stream has a new key,** sent over iroh's encrypted connection. `cloudy-host` and
   `cloudy-client` then listen only on the PC itself, at `127.0.0.1`.
8. **Offline when closed.** The PC can be reached only while the app is open.
9. **No secrets in logs:** no codes, keys, identities, or addresses of friends.
10. **Direct or not at all.** The screen never goes through a relay, not even encrypted. If the PCs can't
    reach each other directly, the app says so and sends nothing. The same applies if a direct
    connection is lost later.

## Attacks and answers

| Attack | Answer |
|---|---|
| Someone finds an old code in a chat | It was used or has expired (2) |
| Someone uses the code before the friend does | The words differ, and the sharer declines (3) |
| Someone replaces the code in the chat | The words differ (3) |
| A stranger connects over the internet | Rejected by identity (4) |
| Many connections, to slow the PC down | Limits on waiting connections and attempts, and iroh's address check (`Incoming::retry`) |
| A relay reads or changes the video | It never gets the video (10) |
| A former friend connects | Rejected (6) |
| A friend sends damaged video or packets | See below |

## What remains

- **Friends see each other's IP address** on a direct connection, as in most calls and games. The
  app must say so before the first friend is added. iroh 1.7.0 can use only the relay, which hides
  the addresses from friends, but see the speed below.
- **iroh's servers see metadata.** Its public relays see the
  [IP addresses, times, and amount of data](https://docs.iroh.computer/concepts/security-privacy), not
  the content. Its DNS service publishes which relay an identity uses, to anyone who
  knows that identity.
- **The free relays are for
  [development and hobby use](https://docs.iroh.computer/iroh-services/relays/public).** They
  limit speed, promise nothing, and officially support only the newest iroh.
- **A hostile friend, or a friend's infected PC,** can send bad data to the packet and H.264
  decoders, which are C and C++. Approval limits who can do this. It does not make the decoders safe.
- **Someone who controls the PC** has its keys and its screen.
- **No independent audit** was found, of iroh or of Cloudy.

iroh's record matters too. It published
[ten advisories](https://github.com/n0-computer/iroh/security/advisories) between October and
December 2026, four of them rated high. Most concern relays, but several also affected
apps. All are fixed in 1.6.0 or earlier; 1.7.0 was the newest on 30 December 2026. This shows that
problems get fixed, and that an old copy of Cloudy would become unsafe.

## First measurements

On 30 December 2026, a test program carried the packets of `cloudy-host` to `cloudy-client` through
iroh 1.7.0. Both ends ran on one laptop, whose Wi-Fi uploaded about 66 Mbps. Each row is one
run of eight seconds, so these are first impressions, not a benchmark.

| Path | Sent | Packets lost | Round trip |
|---|---|---|---|
| Direct, within the laptop | 12 Mbps | 0% | under 1 ms |
| iroh's relay program, on the laptop | 12 Mbps | 0% | under 1 ms |
| Free public relay | 0.5 Mbps | 0% | grew from 0.3 to 1.4 s |
| Free public relay | 0.9 Mbps | 16% | grew from 0.3 to 2.7 s |
| Free public relay | 1.4 Mbps | 42% | not recorded |

**The free relay cannot carry a screen.** Even at 0.5 Mbps, packets piled up faster than it passed
them on. Adaptive video at 4 Mbps showed 6 of 360 pictures. So a friend who cannot be reached
directly needs Tailscale.

**The first connection failed once,** because iroh's DNS service did not know the new identity yet.
A code should therefore also hold the relay's address, and the app should try again.

### Between two networks

On the same day, a PC on a home connection sent to a laptop on a phone's mobile data. For iroh, the
test program used only the real network cards, so that iroh could not use Tailscale's network.
Video is synthetic, adaptive from 4 Mbps, at 30 pictures per second for 12 seconds.

| Path | Test | Pictures shown | Round trip, median and 95% |
|---|---|---|---|
| Tailscale | Video, two runs | 360 and 360 of 360 | 67 and 102 ms, 65 and 99 ms |
| iroh, direct over IPv6 | Video, two runs | 355 and 356 of 360 | 65 and 98 ms, 67 and 100 ms |
| iroh, IPv4 only | Video, one run | 7 of 360 | used the free relay |
| Tailscale | 12 Mbps, one run | 240 of 240 | not recorded |
| iroh, direct over IPv6 | 12 Mbps, two runs | 225 and 236 of 240 | not recorded |

- **The delay was the same as Tailscale's.** Connecting took about 0.6 seconds.
- **iroh lost a few pictures in every run, and Tailscale none.** The cause is not known.
- **IPv4 alone did not become direct** in two runs, although Tailscale managed it on the same networks.
  That may be a limit of the test's setup. Until it is understood, a friend without IPv6 may need
  Tailscale.

### Tailcat

[Tailcat](https://github.com/tailscale/tailcat) is Tailscale's connection code as a library. It needs no
account and no installation, and [croc](https://github.com/schollz/croc) uses it. A test program
carried Cloudy's packets through Tailcat 0.8.0 with rule 10 enforced: a small change in its network code
discards every data packet that would go to a relay. Only the messages that set up the connection
pass, about 500 to 1,300 bytes on each side.

To check the rule, direct connections were switched off on one laptop. With the change, no data
packet left, and 61 were discarded. Without it, 231 went to the relay.

On 30 December 2026, a PC on a home connection sent to a laptop on another network. Video is as above.
The network was slow that day, so compare only the rows here with each other.

| Path | Pictures shown, of 360 | Round trip, median of each run |
|---|---|---|
| Tailscale, three runs | 360, 331, 336 | 300, 243, 232 ms |
| Tailcat, direct over IPv6, three runs | 343, 316, 351 | 175, 324, 254 ms |
| Tailcat, direct over IPv4, two runs | 314, 360 | 279, 266 ms |

- **IPv6 connected in 7 of 7 attempts and IPv4 in 8 of 12,** in about 1 to 3 seconds. The four
  failures sent nothing. Why they failed is not known.
- **The picture was about as good as Tailscale's.** The runs differ more from each other than the two
  paths do.
- **It is experimental.** Its API can change, its public servers can be withdrawn, and its authors say
  it was not designed for two people who don't trust each other. Rules 1 to 9 still apply.
- **Losing the direct path during a stream** has not been tested between two networks.

## Before friends can use it

First, a test program between two PCs on different networks, used only by the author:

- [x] The delay of a direct connection is close to Tailscale's.
- [ ] A direct connection loses no more pictures than Tailscale.
- [ ] Direct connections over IPv4 every time, or a clear reason why not. Tailcat managed 8 of 12.
- [ ] A clear message when a direct connection is not possible. No relay is used (rule 10).
- [x] Cloudy's encrypted packets fit. They have up to 1,248 bytes, and iroh carried up to 1,414 after
      its first moments. Until then, the few larger ones have to be split.

Then, for the feature itself:

- [ ] Tests for each rule: a used, expired, and changed code, a stranger, a removed friend,
      a declined friend, a connection flood, and a second viewer.
- [ ] Fuzz tests for the pairing messages, Cloudy's packets, and the H.264 decoder.
- [ ] A check for known problems in the Rust crates (`cargo audit`), on every pull request and
      every day.
- [ ] iroh 1.6.0 or newer, without 0-RTT data, which can be replayed.
- [ ] The app says when a new version is out. The check must not send anything about the user.
- [ ] A security review of the finished code by someone who did not write it.
