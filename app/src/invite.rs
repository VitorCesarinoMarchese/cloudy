//! The code that a friend pastes. With Tailscale, it holds the host's address and the session key,
//! so anyone who has it and can reach the host can watch. Without, it holds what cloudy-link needs
//! to find the host, and the host still has to let each friend in.
use base64::{Engine, engine::general_purpose::URL_SAFE_NO_PAD};
use std::net::Ipv4Addr;

const PREFIX: &str = "CLOUDY-";
/// From before the app was renamed. Friends may still have these codes.
const OLD_PREFIX: &str = "LARP-";
const TAILSCALE: u8 = 1;
const DIRECT: u8 = 2;
const TAILSCALE_BODY: usize = 1 + 4 + 2 + 32;
const DIRECT_MOST: usize = 1000;
/// How a Tailcat address starts, before the host's 32-byte public key.
const TAILCAT: &str = "tc";
const TAILCAT_KEY: std::ops::Range<usize> = 5..37;

#[derive(Clone, PartialEq, Eq)]
pub enum Invite {
    Tailscale {
        host: Ipv4Addr,
        port: u16,
        key: [u8; 32],
    },
    /// The bytes of a Tailcat address.
    Direct(Vec<u8>),
}

// Written by hand so that a log or a failed test never shows the key.
impl std::fmt::Debug for Invite {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Tailscale { host, port, .. } => write!(f, "Invite({host}:{port})"),
            Self::Direct(_) => write!(f, "Invite(direct)"),
        }
    }
}

impl Invite {
    /// From the text that cloudy-link uses.
    pub fn direct(address: &str) -> Option<Self> {
        let bytes = URL_SAFE_NO_PAD.decode(address.strip_prefix(TAILCAT)?).ok()?;
        let known = bytes.len() <= DIRECT_MOST
            && bytes.len() > TAILCAT_KEY.end
            && bytes[1..TAILCAT_KEY.start] == *b"\x61p\x58\x20";
        known.then_some(Self::Direct(bytes))
    }

    pub fn address(bytes: &[u8]) -> String {
        format!("{TAILCAT}{}", URL_SAFE_NO_PAD.encode(bytes))
    }

    /// The host's lasting identity, which stays the same if the rest of its address changes.
    pub fn identity(bytes: &[u8]) -> String {
        bytes[TAILCAT_KEY]
            .iter()
            .map(|byte| format!("{byte:02x}"))
            .collect()
    }

    pub fn code(&self) -> String {
        let mut bytes = Vec::new();
        match self {
            Self::Tailscale { host, port, key } => {
                bytes.push(TAILSCALE);
                bytes.extend(host.octets());
                bytes.extend(port.to_be_bytes());
                bytes.extend(key);
            }
            Self::Direct(address) => {
                bytes.push(DIRECT);
                bytes.extend(address);
            }
        }
        bytes.extend(crc32fast::hash(&bytes).to_be_bytes());
        format!("{PREFIX}{}", URL_SAFE_NO_PAD.encode(bytes))
    }

    /// Accepts spaces and line breaks, which chat apps add to long text.
    pub fn parse(text: &str) -> Result<Self, &'static str> {
        let text: String = text.split_whitespace().collect();
        if text.is_empty() {
            return Err("Paste the code your friend sent you.");
        }
        let body = text
            .strip_prefix(PREFIX)
            .or_else(|| text.strip_prefix(OLD_PREFIX))
            .ok_or("That isn't a Cloudy code. It should start with CLOUDY-")?;
        let damaged = "That code is incomplete. Copy all of it and try again.";
        let bytes = URL_SAFE_NO_PAD.decode(body).map_err(|_| damaged)?;
        let Some((body, sum)) = bytes.split_last_chunk::<4>() else {
            return Err(damaged);
        };
        if body.is_empty() || crc32fast::hash(body).to_be_bytes() != *sum {
            return Err(damaged);
        }
        let other = "That code is from a different version of Cloudy. Update both sides.";
        if body[0] == DIRECT {
            return Self::direct(&Self::address(&body[1..])).ok_or(other);
        }
        if body[0] != TAILSCALE {
            return Err(other);
        }
        if body.len() != TAILSCALE_BODY {
            return Err(damaged);
        }
        let host = Ipv4Addr::new(body[1], body[2], body[3], body[4]);
        let port = u16::from_be_bytes([body[5], body[6]]);
        if port == 0 || host.is_unspecified() || host.is_multicast() || host.is_broadcast() {
            return Err(damaged);
        }
        let mut key = [0; 32];
        key.copy_from_slice(&body[7..]);
        Ok(Self::Tailscale { host, port, key })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tailscale(host: [u8; 4], port: u16) -> Invite {
        Invite::Tailscale {
            host: host.into(),
            port,
            key: std::array::from_fn(|i| i as u8 * 7),
        }
    }

    fn direct() -> Invite {
        let mut bytes = b"\xa2\x61p\x58\x20".to_vec();
        bytes.extend((0..100u8).map(|i| i.wrapping_mul(3)));
        Invite::direct(&Invite::address(&bytes)).unwrap()
    }

    fn invites() -> [Invite; 2] {
        [tailscale([192, 0, 2, 10], 47100), direct()]
    }

    #[test]
    fn survives_a_chat_app() {
        for invite in invites() {
            let code = invite.code();
            assert_eq!(Invite::parse(&code), Ok(invite.clone()));
            let wrapped = format!("  {}\r\n {} \n", &code[..20], &code[20..]);
            assert_eq!(Invite::parse(&wrapped), Ok(invite));
        }
    }

    #[test]
    fn accepts_a_code_from_before_the_rename() {
        let [invite, _] = invites();
        let code = invite.code().replace(PREFIX, OLD_PREFIX);
        assert!(code.starts_with("LARP-"));
        assert_eq!(Invite::parse(&code), Ok(invite));
    }

    #[test]
    fn rejects_every_changed_or_missing_character() {
        for code in invites().map(|invite| invite.code()) {
            for i in 0..code.len() {
                assert!(Invite::parse(&code[..i]).is_err());
                let mut changed = code.clone().into_bytes();
                changed[i] = if changed[i] == b'A' { b'B' } else { b'A' };
                assert!(Invite::parse(std::str::from_utf8(&changed).unwrap()).is_err());
            }
        }
        for text in ["", "hello", "CLOUDY-", "CLOUDY-é", "cloudy", "LARP-"] {
            assert!(Invite::parse(text).is_err());
        }
    }

    #[test]
    fn rejects_unusable_addresses() {
        for (host, port) in [([0, 0, 0, 0], 1), ([224, 0, 0, 1], 1), ([192, 0, 2, 1], 0)] {
            assert!(Invite::parse(&tailscale(host, port).code()).is_err());
        }
        for address in ["", "tc", "tcAAAA", "xxomFwWCA"] {
            assert_eq!(Invite::direct(address), None);
        }
        assert!(Invite::parse(&Invite::Direct(vec![0; 60]).code()).is_err());
    }

    #[test]
    fn knows_who_a_direct_code_belongs_to() {
        let Invite::Direct(bytes) = direct() else { panic!() };
        assert!(Invite::identity(&bytes).starts_with("000306090c"));
        assert_eq!(Invite::identity(&bytes).len(), 64);
    }

    #[test]
    fn debug_output_hides_the_key() {
        assert_eq!(
            format!("{:?}", invites()),
            "[Invite(192.0.2.10:47100), Invite(direct)]"
        );
    }
}
