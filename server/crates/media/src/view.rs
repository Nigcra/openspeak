//! The one video stream a client receives, whoever it is watching.

use openspeak_protocol::{H264_PAYLOAD_TYPE, SessionId};

use crate::slots::MAX_GAP;

/// Whether a packet is the first of a picture that can be decoded without any other.
///
/// For VP9 the bits are those of the payload descriptor, RFC 9628: P (inter-picture
/// predicted) and B (start of a frame). In H.264 (RFC 6184) clients begin such a picture with
/// the sequence parameter set, alone in a packet, or else with an IDR slice.
pub fn starts_keyframe(payload_type: u8, payload: &[u8]) -> bool {
    let Some(&first) = payload.first() else { return false };
    if payload_type != H264_PAYLOAD_TYPE {
        return first & 0x48 == 0x08;
    }
    const SPS: u8 = 7;
    const IDR: u8 = 5;
    const FU_A: u8 = 28;
    match first & 0x1f {
        SPS | IDR => true,
        // A fragment: its own header says where it begins and of which kind it is.
        FU_A => payload.get(1).is_some_and(|fu| fu & 0x80 != 0 && fu & 0x1f == IDR),
        _ => false,
    }
}

#[derive(Debug, Default)]
pub struct View {
    source: Option<Source>,
    last_seq: u64,
    /// Nothing can be shown until a keyframe comes.
    waiting: bool,
}

#[derive(Debug, Clone, Copy)]
struct Source {
    sharer: SessionId,
    seq_offset: i64,
    first_seq: u64,
}

impl View {
    /// Starts over, with the same or another sharer.
    pub fn restart(&mut self) {
        (self.source, self.waiting) = (None, true);
    }

    /// The client lost something that cannot be repaired.
    pub fn want_keyframe(&mut self) {
        self.waiting = true;
    }

    pub fn waiting(&self) -> bool {
        self.waiting
    }

    /// Returns the outgoing sequence number, or `None` if the packet is of no use: every
    /// sharer has to begin with a keyframe.
    pub fn rewrite(&mut self, sharer: SessionId, seq: u64, keyframe_start: bool) -> Option<u64> {
        // After a leap, the client could not decrypt what comes; see `MAX_GAP`. So much is
        // missing then that it needs a keyframe anyway.
        let most = (self.last_seq + MAX_GAP) as i64;
        if self.source.is_some_and(|s| s.sharer == sharer && seq as i64 + s.seq_offset > most) {
            self.restart();
        }
        let source = match self.source.filter(|s| s.sharer == sharer) {
            Some(source) => source,
            None if keyframe_start => {
                let first_seq = self.last_seq + 1;
                let seq_offset = first_seq as i64 - seq as i64;
                *self.source.insert(Source { sharer, seq_offset, first_seq })
            }
            None => {
                self.waiting = true;
                return None;
            }
        };
        let out = u64::try_from(seq as i64 + source.seq_offset).ok()?;
        if out < source.first_seq {
            return None;
        }
        if keyframe_start && out > self.last_seq {
            self.waiting = false;
        }
        self.last_seq = self.last_seq.max(out);
        Some(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keyframes_are_recognized() {
        let vp9 = openspeak_protocol::VP9_PAYLOAD_TYPE;
        let (begin, middle, inter) = (0x08, 0x00, 0x48);
        assert!(starts_keyframe(vp9, &[begin, 1, 2]));
        assert!(!starts_keyframe(vp9, &[middle, 1, 2]) && !starts_keyframe(vp9, &[inter, 1, 2]));
        assert!(!starts_keyframe(vp9, &[]));

        let h264 = H264_PAYLOAD_TYPE;
        let (sps, idr, slice, fragment) = (0x67, 0x65, 0x41, 0x7c);
        assert!(starts_keyframe(h264, &[sps, 1]) && starts_keyframe(h264, &[idr, 1]));
        assert!(!starts_keyframe(h264, &[slice, 1]));
        assert!(starts_keyframe(h264, &[fragment, 0x85, 1]), "first fragment of an IDR slice");
        assert!(!starts_keyframe(h264, &[fragment, 0x05, 1]), "a later one");
        assert!(!starts_keyframe(h264, &[fragment, 0x81, 1]), "of another slice");
    }

    #[test]
    fn every_sharer_begins_with_a_keyframe() {
        let mut view = View::default();
        assert_eq!(view.rewrite(1, 500, false), None);
        assert!(view.waiting());
        assert_eq!(view.rewrite(1, 501, true), Some(1));
        assert!(!view.waiting());
        assert_eq!(view.rewrite(1, 503, false), Some(3), "loss stays visible");
        assert_eq!(view.rewrite(1, 502, false), Some(2), "and can be repaired");
        assert_eq!(view.rewrite(1, 500, false), None, "from before the keyframe");

        assert_eq!(view.rewrite(2, 9000, false), None);
        assert_eq!(view.rewrite(2, 9001, true), Some(4), "numbers are never used twice");
        view.restart();
        assert_eq!(view.rewrite(2, 9002, false), None);
        assert_eq!(view.rewrite(2, 9003, true), Some(5));
    }

    #[test]
    fn clients_do_not_see_leaps() {
        let mut view = View::default();
        assert_eq!(view.rewrite(1, 1, true), Some(1));
        assert_eq!(view.rewrite(1, 1 + MAX_GAP, false), Some(1 + MAX_GAP), "this is loss");
        assert_eq!(view.rewrite(1, 40_000, false), None);
        assert!(view.waiting());
        assert_eq!(view.rewrite(1, 40_001, false), None);
        assert_eq!(view.rewrite(1, 80_000, true), Some(2 + MAX_GAP));
        assert_eq!(view.rewrite(1, 1 << 40, true), Some(3 + MAX_GAP));
        assert!(!view.waiting());
    }
}
