# Plan: friends without Tailscale

**Status: a plan. None of this is built.** It is milestone 13. A test program exists for
the measurements below.

Today a friend must install Tailscale, make an account, accept a shared PC, and paste a code.
The goal is to install Cloudy, paste one code once, and from then on click a name in a list.

[iroh](https://docs.rs/crate/iroh/latest) would connect the two PCs. It finds a direct path
through home routers where it can, and otherwise passes the encrypted traffic through a relay.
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

## Attacks and answers

| Attack | Answer |
|---|---|
| Someone finds an old code in a chat | It was used or has expired (2) |
| Someone uses the code before the friend does | The words differ, and the sharer declines (3) |
| Someone replaces the code in the chat | The words differ (3) |
| A stranger connects over the internet | Rejected by identity (4) |
| Many connections, to slow the PC down | Limits on waiting connections and attempts, and iroh's address check (`Incoming::retry`) |
| A relay reads or changes the video | It cannot: iroh encrypts from end to end |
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
directly needs Tailscale, or a relay that Cloudy pays for.

**The first connection failed once,** because iroh's DNS service did not know the new identity yet.
A code should therefore also hold the relay's address, and the app should try again.

A direct connection between two homes has not been tested.

## Before friends can use it

First, a test program between two PCs on different networks, used only by the author:

- [ ] The delay and smoothness of a direct connection are close to Tailscale's.
- [ ] A relay that is fast enough for the connections that cannot be direct. The free one is not.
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
