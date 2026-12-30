//! The code that a friend pastes. It holds the host's address and the session key, so
//! anyone who has it can watch.
use base64::{Engine, engine::general_purpose::URL_SAFE_NO_PAD};
use std::net::Ipv4Addr;

const PREFIX: &str = "CLOUDY-";
/// From before the app was renamed. Friends may still have these codes.
const OLD_PREFIX: &str = "LARP-";
const VERSION: u8 = 1;
const BODY: usize = 1 + 4 + 2 + 32;

#[derive(Clone, PartialEq, Eq)]
pub struct Invite {
    pub host: Ipv4Addr,
    pub port: u16,
    pub key: [u8; 32],
}

// Written by hand so that a log or a failed test never shows the key.
impl std::fmt::Debug for Invite {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "Invite({}:{})", self.host, self.port)
    }
}

impl Invite {
    pub fn code(&self) -> String {
        let mut bytes = Vec::with_capacity(BODY + 4);
        bytes.push(VERSION);
        bytes.extend(self.host.octets());
        bytes.extend(self.port.to_be_bytes());
        bytes.extend(self.key);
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
        if bytes.len() != BODY + 4 {
            return Err(damaged);
        }
        let (body, sum) = bytes.split_at(BODY);
        if crc32fast::hash(body).to_be_bytes() != sum {
            return Err(damaged);
        }
        if body[0] != VERSION {
            return Err("That code is from a different version of Cloudy. Update both sides.");
        }
        let host = Ipv4Addr::new(body[1], body[2], body[3], body[4]);
        let port = u16::from_be_bytes([body[5], body[6]]);
        if port == 0 || host.is_unspecified() || host.is_multicast() || host.is_broadcast() {
            return Err(damaged);
        }
        let mut key = [0; 32];
        key.copy_from_slice(&body[7..]);
        Ok(Self { host, port, key })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn invite() -> Invite {
        Invite {
            host: Ipv4Addr::new(192, 0, 2, 10),
            port: 47100,
            key: std::array::from_fn(|i| i as u8 * 7),
        }
    }

    #[test]
    fn survives_a_chat_app() {
        let code = invite().code();
        assert_eq!(Invite::parse(&code), Ok(invite()));
        let wrapped = format!("  {}\r\n {} \n", &code[..20], &code[20..]);
        assert_eq!(Invite::parse(&wrapped), Ok(invite()));
    }

    #[test]
    fn accepts_a_code_from_before_the_rename() {
        let code = invite().code().replace(PREFIX, OLD_PREFIX);
        assert!(code.starts_with("LARP-"));
        assert_eq!(Invite::parse(&code), Ok(invite()));
    }

    #[test]
    fn rejects_every_changed_or_missing_character() {
        let code = invite().code();
        for i in 0..code.len() {
            assert!(Invite::parse(&code[..i]).is_err());
            let mut changed = code.clone().into_bytes();
            changed[i] = if changed[i] == b'A' { b'B' } else { b'A' };
            assert!(Invite::parse(std::str::from_utf8(&changed).unwrap()).is_err());
        }
        for text in ["", "hello", "CLOUDY-", "CLOUDY-é", "cloudy", "LARP-"] {
            assert!(Invite::parse(text).is_err());
        }
    }

    #[test]
    fn rejects_unusable_addresses_and_versions() {
        for (host, port) in [([0, 0, 0, 0], 1), ([224, 0, 0, 1], 1), ([192, 0, 2, 1], 0)] {
            let host = Ipv4Addr::from(host);
            let code = Invite {
                host,
                port,
                ..invite()
            }
            .code();
            assert!(Invite::parse(&code).is_err());
        }
    }

    #[test]
    fn debug_output_hides_the_key() {
        assert_eq!(format!("{:?}", invite()), "Invite(192.0.2.10:47100)");
    }
}
