//! Pictures of channels: small PNG files, which the web interface makes from whatever somebody
//! chooses. The server never decodes them, and only checks that they are what they should be.

use sha2::{Digest, Sha256};

const SIZE: u32 = 64;
/// More than such a picture takes without compression.
const MAX_BYTES: usize = 32 * 1024;

/// Names a picture: what is behind it never changes.
pub fn hash(png: &[u8]) -> String {
    Sha256::digest(png).iter().map(|b| format!("{b:02x}")).collect()
}

/// Whether it is a PNG file of the right size: all its parts are there, the first says how large
/// the picture is, and nothing follows the last.
pub fn valid(png: &[u8]) -> bool {
    if png.len() > MAX_BYTES {
        return false;
    }
    let Some(mut rest) = png.strip_prefix(b"\x89PNG\r\n\x1a\n") else { return false };
    let mut first = true;
    loop {
        let Some((length, after)) = rest.split_first_chunk::<4>() else { return false };
        let Some((kind, after)) = after.split_first_chunk::<4>() else { return false };
        let length = u32::from_be_bytes(*length) as usize;
        let Some((content, after)) = after.split_at_checked(length) else { return false };
        let Some((_checksum, after)) = after.split_first_chunk::<4>() else { return false };
        if first {
            let size = [SIZE.to_be_bytes(), SIZE.to_be_bytes()].concat();
            if kind != b"IHDR" || length != 13 || !content.starts_with(&size) {
                return false;
            }
            first = false;
        }
        if kind == b"IEND" {
            return after.is_empty();
        }
        rest = after;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn part(kind: &[u8; 4], content: &[u8]) -> Vec<u8> {
        let length = u32::try_from(content.len()).unwrap().to_be_bytes();
        [&length[..], kind, content, &[0; 4]].concat()
    }

    fn file(width: u32, height: u32, data: usize) -> Vec<u8> {
        let header = [&width.to_be_bytes()[..], &height.to_be_bytes(), &[8, 6, 0, 0, 0]].concat();
        let start = b"\x89PNG\r\n\x1a\n".to_vec();
        let data = vec![0; data];
        [start, part(b"IHDR", &header), part(b"IDAT", &data), part(b"IEND", &[])].concat()
    }

    #[test]
    fn only_small_pngs_of_one_size_are_icons() {
        let good = file(64, 64, 500);
        assert!(valid(&good));
        assert!(!valid(&file(64, 65, 500)));
        assert!(!valid(&file(6400, 64, 500)));
        assert!(!valid(&file(64, 64, MAX_BYTES)));
        assert!(!valid(&[&good[..], b"<script>"].concat()));
        for length in 0..good.len() {
            assert!(!valid(&good[..length]), "cut off after {length}");
        }
        assert!(!valid(b"<svg xmlns='http://www.w3.org/2000/svg'/>"));
    }
}
