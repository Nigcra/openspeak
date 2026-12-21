//! What made-up speakers send: a valid Opus packet of silence that carries, in its padding, what
//! a listener needs to check and time it.
//!
//! The packet is code 3 (RFC 6716, 3.2.5) with one frame and padding. Decoders skip padding, so a
//! real client that ends up in a channel of the load generator hears silence, not noise.

/// Marks packets of the load generator, so that anything else is told apart.
const MAGIC: [u8; 4] = *b"OSLG";
/// TOC: configuration 31 (CELT, fullband, 20 ms), mono, code 3.
const TOC: u8 = 31 << 3 | 3;
/// One frame, constant bitrate, padding follows.
const FRAME_COUNT: u8 = 0x40 | 1;
/// The frame libopus makes of digital silence.
const SILENCE: [u8; 2] = [0xff, 0xfe];
/// About as large as speech at 32 kbit/s, so that the server has the usual work.
pub const SIZE: usize = 80;
const PADDING: usize = SIZE - 3 - SILENCE.len();
const STAMP: usize = 28;

/// What a listener learns from a packet.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Stamp {
    /// Different for every run, so that packets of an earlier one are not counted.
    pub run: u32,
    /// Number of the made-up client that spoke.
    pub speaker: u16,
    /// Where the speaker was when it spoke.
    pub channel: u32,
    /// How long the speaker had been there, in milliseconds, at most `u16::MAX`.
    pub settled_ms: u16,
    /// Counts the packets of this speaker, without gaps.
    pub seq: u32,
    /// When it was sent, in microseconds since the load generator started.
    pub sent_us: u64,
}

impl Stamp {
    pub fn packet(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(SIZE);
        out.extend([TOC, FRAME_COUNT, PADDING as u8]);
        out.extend(SILENCE);
        out.extend(MAGIC);
        out.extend(self.run.to_le_bytes());
        out.extend(self.speaker.to_le_bytes());
        out.extend(self.channel.to_le_bytes());
        out.extend(self.settled_ms.to_le_bytes());
        out.extend(self.seq.to_le_bytes());
        out.extend(self.sent_us.to_le_bytes());
        out.resize(SIZE, 0);
        out
    }

    /// `None` for anything the load generator did not send.
    pub fn read(packet: &[u8]) -> Option<Self> {
        if packet.len() != SIZE || packet[..3] != [TOC, FRAME_COUNT, PADDING as u8] {
            return None;
        }
        let stamp = &packet[3 + SILENCE.len()..][..MAGIC.len() + STAMP];
        let (magic, rest) = stamp.split_at(MAGIC.len());
        if magic != MAGIC {
            return None;
        }
        let take = |at: usize, n: usize| &rest[at..at + n];
        Some(Self {
            run: u32::from_le_bytes(take(0, 4).try_into().ok()?),
            speaker: u16::from_le_bytes(take(4, 2).try_into().ok()?),
            channel: u32::from_le_bytes(take(6, 4).try_into().ok()?),
            settled_ms: u16::from_le_bytes(take(10, 2).try_into().ok()?),
            seq: u32::from_le_bytes(take(12, 4).try_into().ok()?),
            sent_us: u64::from_le_bytes(take(16, 8).try_into().ok()?),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stamps_come_back_as_they_went() {
        let stamp = Stamp {
            run: 0xdead_beef,
            speaker: 77,
            channel: 1234,
            settled_ms: 900,
            seq: 5,
            sent_us: 1 << 40,
        };
        let packet = stamp.packet();
        assert_eq!(packet.len(), SIZE);
        assert_eq!(Stamp::read(&packet), Some(stamp));
    }

    /// The rules of RFC 6716 for a code 3 packet with padding, checked by hand.
    #[test]
    fn the_packet_is_valid_opus() {
        let packet =
            Stamp { run: 1, speaker: 2, channel: 3, settled_ms: 4, seq: 5, sent_us: 6 }.packet();
        assert_eq!(packet[0] & 3, 3, "code 3");
        let count = packet[1];
        assert_eq!(count & 0x80, 0, "constant bitrate");
        assert_ne!(count & 0x40, 0, "padding");
        let frames = usize::from(count & 0x3f);
        assert_eq!(frames, 1);
        let padding = usize::from(packet[2]);
        assert!(padding < 255, "one byte says how much");
        // What is left after the header and padding is split evenly among the frames.
        let frame_bytes = packet.len() - 3 - padding;
        assert_eq!(frame_bytes % frames, 0);
        assert_eq!(&packet[3..3 + frame_bytes], &SILENCE);
    }

    #[test]
    fn other_packets_are_not_taken_for_ours() {
        assert_eq!(Stamp::read(&[0xf8, 0xff, 0xfe]), None);
        let mut packet =
            Stamp { run: 1, speaker: 2, channel: 3, settled_ms: 4, seq: 5, sent_us: 6 }.packet();
        packet[5] = b'X';
        assert_eq!(Stamp::read(&packet), None);
    }
}
