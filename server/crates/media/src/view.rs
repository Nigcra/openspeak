//! The one video stream a client receives, whoever it is watching.

use openspeak_protocol::SessionId;

/// Whether a VP9 packet is the first of a picture that can be decoded without any other.
/// The bits are those of the payload descriptor, RFC 9628: P (inter-picture predicted) and
/// B (start of a frame).
pub fn starts_keyframe(payload: &[u8]) -> bool {
    payload.first().is_some_and(|flags| flags & 0x48 == 0x08)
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
        let (begin, middle, inter) = (0x08, 0x00, 0x48);
        assert!(starts_keyframe(&[begin, 1, 2]));
        assert!(!starts_keyframe(&[middle, 1, 2]) && !starts_keyframe(&[inter, 1, 2]));
        assert!(!starts_keyframe(&[]));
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
}
