//! Codes from an authenticator app (TOTP, RFC 6238) as a second step when logging in to the
//! web interface: HMAC-SHA1, 6 digits, a new code every 30 seconds. That is what every app
//! understands, whatever else they offer.

use std::time::{SystemTime, UNIX_EPOCH};

use aws_lc_rs::hmac;
use openspeak_protocol::ErrorCode;
use tracing::error;

use crate::refusal::{Refusal, refuse};

/// 160 bits, as RFC 4226 recommends.
pub(crate) const SECRET_BYTES: usize = 20;
const STEP_SECONDS: u64 = 30;
const DIGITS: u32 = 6;
/// Codes of the step before and after count as well, for clocks that are a little off.
const TOLERANCE: u64 = 1;

const BASE32: &[u8; 32] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

pub(crate) fn new_secret() -> Result<Vec<u8>, Refusal> {
    let mut secret = vec![0; SECRET_BYTES];
    getrandom::fill(&mut secret).map_err(|e| {
        error!("no random numbers: {e}");
        refuse(ErrorCode::Unavailable, "cannot create a secret right now")
    })?;
    Ok(secret)
}

/// How the apps want the secret typed in: Base32 without padding.
pub(crate) fn encode(secret: &[u8]) -> String {
    let mut text = String::new();
    let (mut buffer, mut bits) = (0u32, 0);
    for byte in secret {
        buffer = buffer << 8 | u32::from(*byte);
        bits += 8;
        while bits >= 5 {
            bits -= 5;
            text.push(char::from(BASE32[(buffer >> bits & 31) as usize]));
        }
    }
    if bits > 0 {
        text.push(char::from(BASE32[(buffer << (5 - bits) & 31) as usize]));
    }
    text
}

/// Accepts what people may type: lower case, spaces and padding.
pub fn decode(text: &str) -> Option<Vec<u8>> {
    let mut secret = Vec::new();
    let (mut buffer, mut bits) = (0u32, 0);
    for c in text.chars().filter(|c| !c.is_whitespace() && *c != '=' && *c != '-') {
        let value = BASE32.iter().position(|b| char::from(*b) == c.to_ascii_uppercase())?;
        buffer = buffer << 5 | value as u32;
        bits += 5;
        if bits >= 8 {
            bits -= 8;
            secret.push((buffer >> bits & 0xff) as u8);
        }
    }
    Some(secret)
}

/// The link the apps read from a QR code.
pub(crate) fn uri(issuer: &str, account: &str, secret: &[u8]) -> String {
    let issuer = escape(issuer);
    format!(
        "otpauth://totp/{issuer}:{}?secret={}&issuer={issuer}&algorithm=SHA1&digits={DIGITS}&period={STEP_SECONDS}",
        escape(account),
        encode(secret),
    )
}

fn escape(text: &str) -> String {
    let mut escaped = String::new();
    for byte in text.bytes() {
        match byte {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'.' | b'_' | b'~' => {
                escaped.push(char::from(byte));
            }
            _ => escaped.push_str(&format!("%{byte:02X}")),
        }
    }
    escaped
}

/// The QR code of `text` as rows of `true` for dark modules, without the quiet zone.
pub(crate) fn qr(text: &str) -> Result<Vec<Vec<bool>>, Refusal> {
    let code = qrcode::QrCode::new(text.as_bytes())
        .map_err(|_| refuse(ErrorCode::InvalidRequest, "the name is too long for a QR code"))?;
    let width = code.width();
    let dark: Vec<bool> = code.to_colors().into_iter().map(|c| c == qrcode::Color::Dark).collect();
    Ok(dark.chunks(width).map(<[bool]>::to_vec).collect())
}

/// The time step the code belongs to if it is right now, so that it can be used only once.
pub(crate) fn check(secret: &[u8], code: &str) -> Option<u64> {
    check_at(secret, code, now())
}

fn check_at(secret: &[u8], code: &str, seconds: u64) -> Option<u64> {
    let code: String = code.chars().filter(|c| !c.is_whitespace()).collect();
    if code.len() != DIGITS as usize || !code.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let code: u32 = code.parse().ok()?;
    let current = seconds / STEP_SECONDS;
    let mut found = None;
    // All of them, so that the answer takes as long whichever matches.
    for step in current.saturating_sub(TOLERANCE)..=current + TOLERANCE {
        if hotp(secret, step) == code {
            found = Some(step);
        }
    }
    found
}

/// What an app shows `seconds` after 1970, as tests need it.
pub fn code_at(secret: &[u8], seconds: u64) -> String {
    format!("{:06}", hotp(secret, seconds / STEP_SECONDS))
}

/// RFC 4226.
fn hotp(secret: &[u8], counter: u64) -> u32 {
    let key = hmac::Key::new(hmac::HMAC_SHA1_FOR_LEGACY_USE_ONLY, secret);
    let tag = hmac::sign(&key, &counter.to_be_bytes());
    let hash = tag.as_ref();
    let offset = usize::from(hash[hash.len() - 1] & 0x0f);
    let bytes = [hash[offset] & 0x7f, hash[offset + 1], hash[offset + 2], hash[offset + 3]];
    u32::from_be_bytes(bytes) % 10u32.pow(DIGITS)
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs()
}

#[cfg(test)]
mod tests {
    use super::*;

    const RFC_SECRET: &[u8] = b"12345678901234567890";

    #[test]
    fn matches_the_rfc() {
        // RFC 6238, appendix B, with the last 6 of the 8 digits.
        for (seconds, code) in
            [(59, "287082"), (1_111_111_109, "081804"), (1_234_567_890, "005924")]
        {
            assert_eq!(check_at(RFC_SECRET, code, seconds), Some(seconds / 30), "{seconds}");
        }
    }

    #[test]
    fn neighbors_count_but_nothing_further() {
        let code = format!("{:06}", hotp(RFC_SECRET, 1000));
        assert_eq!(check_at(RFC_SECRET, &code, 999 * 30), Some(1000));
        assert_eq!(check_at(RFC_SECRET, &code, 1001 * 30 + 29), Some(1000));
        assert_eq!(check_at(RFC_SECRET, &code, 1002 * 30), None);
        assert_eq!(check_at(RFC_SECRET, "12345", 1000 * 30), None);
        assert_eq!(check_at(RFC_SECRET, "abcdef", 1000 * 30), None);
        let spaced = format!("{} {}", &code[..3], &code[3..]);
        assert_eq!(check_at(RFC_SECRET, &spaced, 1000 * 30), Some(1000));
    }

    #[test]
    fn base32_both_ways() {
        // RFC 4648.
        assert_eq!(encode(b"foobar"), "MZXW6YTBOI");
        assert_eq!(decode("mzxw 6ytb oi======"), Some(b"foobar".to_vec()));
        assert_eq!(decode("MZ1"), None);
        let secret = new_secret().unwrap();
        assert_eq!(decode(&encode(&secret)), Some(secret));
    }

    #[test]
    fn uri_escapes_names() {
        let uri = uri("My Server", "anna&co", b"foobar");
        assert_eq!(
            uri,
            "otpauth://totp/My%20Server:anna%26co?secret=MZXW6YTBOI&issuer=My%20Server\
             &algorithm=SHA1&digits=6&period=30"
        );
        let rows = qr(&uri).unwrap();
        assert!(rows.len() >= 21 && rows.iter().all(|r| r.len() == rows.len()));
    }
}
