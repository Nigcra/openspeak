//! Sound from bots. They have no WebRTC connection: they send finished Opus packets over
//! their WebSocket, which delivers them in bursts. Here they wait for their turn and leave at
//! the pace they were recorded at, so that listeners hear them like any speaker.

use std::collections::VecDeque;
use std::time::{Duration, Instant};

/// More than this waiting is refused: a bot must not send faster than it plays.
const MAX_QUEUED: Duration = Duration::from_secs(1);
/// After a pause this long, the next packet starts a new stretch.
const PAUSE: Duration = Duration::from_millis(200);
/// Packets this late are not made up for by sending faster; the pace starts anew.
const BEHIND: Duration = Duration::from_millis(100);
/// The largest packet Opus can produce for one frame.
const MAX_PAYLOAD: usize = 1275;
/// What a packet of Opus can hold at most, in 48 kHz samples.
const MAX_SAMPLES: u32 = 48 * 120;

/// The length of an Opus packet in 48 kHz samples, from its first bytes (RFC 6716, 3.1).
/// `None` for packets that are not valid Opus.
pub fn opus_samples(packet: &[u8]) -> Option<u32> {
    let toc = *packet.first()?;
    let config = toc >> 3;
    // Frame lengths in tenths of a millisecond.
    let tenths: u32 = match config {
        0..=11 => [100, 200, 400, 600][usize::from(config % 4)],
        12..=15 => [100, 200][usize::from(config % 2)],
        _ => [25, 50, 100, 200][usize::from(config % 4)],
    };
    let frames = match toc & 3 {
        0 => 1,
        1 | 2 => 2,
        _ => u32::from(*packet.get(1)? & 0x3f),
    };
    let samples = frames * tenths * 48 / 10;
    (frames > 0 && samples <= MAX_SAMPLES).then_some(samples)
}

pub struct Packet {
    pub payload: Vec<u8>,
    pub seq: u64,
    pub timestamp: u32,
    /// Starts a new stretch after a pause.
    pub stretch: u64,
}

#[derive(Default)]
pub struct BotSound {
    queue: VecDeque<(Vec<u8>, u32)>,
    queued_samples: u32,
    /// When the next packet is due, while something waits.
    due: Option<Instant>,
    /// When the packet after the last one sent would be due.
    next_slot: Option<Instant>,
    seq: u64,
    timestamp: u32,
    stretch: u64,
    last_sent: Option<Instant>,
}

impl BotSound {
    /// Queues a packet. False if it is not Opus, or the bot sends faster than it plays.
    pub fn push(&mut self, payload: Vec<u8>, now: Instant) -> bool {
        if payload.len() > MAX_PAYLOAD {
            return false;
        }
        let Some(samples) = opus_samples(&payload) else { return false };
        if Duration::from_millis(u64::from(self.queued_samples / 48)) >= MAX_QUEUED {
            return false;
        }
        self.queued_samples += samples;
        self.queue.push_back((payload, samples));
        if self.due.is_none() {
            // In time, it follows the one before seamlessly.
            self.due = Some(self.next_slot.filter(|at| *at > now).unwrap_or(now));
        }
        true
    }

    pub fn due(&self) -> Option<Instant> {
        self.due
    }

    /// The packet whose time has come, if any. Call until it returns `None`.
    pub fn next(&mut self, now: Instant) -> Option<Packet> {
        let due = self.due.filter(|due| *due <= now)?;
        let Some((payload, samples)) = self.queue.pop_front() else {
            self.due = None;
            return None;
        };
        self.queued_samples -= samples;
        let paused = self.last_sent.is_none_or(|at| now.saturating_duration_since(at) > PAUSE);
        if paused {
            self.stretch += 1;
            if let Some(at) = self.last_sent {
                // The clock runs on during the pause, as it would for somebody talking.
                let silence = now.saturating_duration_since(at).as_millis() as u32 * 48;
                self.timestamp = self.timestamp.wrapping_add(silence);
            }
        }
        let packet =
            Packet { payload, seq: self.seq, timestamp: self.timestamp, stretch: self.stretch };
        self.seq += 1;
        self.timestamp = self.timestamp.wrapping_add(samples);
        self.last_sent = Some(now);
        // A late wakeup is made up for by sending the next packets sooner, unless it is far behind.
        let start = if now.saturating_duration_since(due) > BEHIND { now } else { due };
        let next = start + Duration::from_micros(u64::from(samples) * 1000 / 48);
        self.next_slot = Some(next);
        self.due = (!self.queue.is_empty()).then_some(next);
        Some(packet)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// 20 ms of CELT fullband, one frame.
    const FRAME: [u8; 3] = [0xf8, 0xff, 0xfe];

    #[test]
    fn knows_how_long_packets_are() {
        assert_eq!(opus_samples(&FRAME), Some(960));
        assert_eq!(opus_samples(&[0x08]), Some(960), "SILK 20 ms");
        assert_eq!(opus_samples(&[0xf9]), Some(1920), "two frames");
        assert_eq!(opus_samples(&[0xfb, 0x03]), Some(2880), "three frames");
        assert_eq!(opus_samples(&[0xfb, 0x00]), None, "no frames");
        assert_eq!(opus_samples(&[0x1b, 0x03]), None, "more than 120 ms");
        assert_eq!(opus_samples(&[]), None);
    }

    #[test]
    fn plays_at_the_recorded_pace() {
        let start = Instant::now();
        let mut sound = BotSound::default();
        for _ in 0..5 {
            assert!(sound.push(FRAME.to_vec(), start));
        }
        let first = sound.next(start).unwrap();
        assert!(sound.next(start).is_none(), "the next one is not due yet");
        let at = sound.due().unwrap();
        assert_eq!(at - start, Duration::from_millis(20));
        let second = sound.next(at).unwrap();
        assert_eq!((second.seq, second.timestamp), (first.seq + 1, first.timestamp + 960));
        assert_eq!(second.stretch, first.stretch);
    }

    #[test]
    fn refuses_what_it_cannot_play_and_floods() {
        let now = Instant::now();
        let mut sound = BotSound::default();
        assert!(!sound.push(vec![], now));
        let accepted = (0..100).filter(|_| sound.push(FRAME.to_vec(), now)).count();
        assert_eq!(accepted, 50, "a second of sound");
    }

    #[test]
    fn a_pause_starts_a_new_stretch_and_the_clock_runs_on() {
        let start = Instant::now();
        let mut sound = BotSound::default();
        sound.push(FRAME.to_vec(), start);
        sound.next(start).unwrap();
        assert!(sound.due().is_none(), "nothing is waiting");
        // What arrives a little early waits for its turn.
        sound.push(FRAME.to_vec(), start + Duration::from_millis(5));
        assert_eq!(sound.due(), Some(start + Duration::from_millis(20)));
        let first = sound.next(start + Duration::from_millis(20)).unwrap();
        let later = start + Duration::from_millis(20) + Duration::from_secs(1);
        sound.push(FRAME.to_vec(), later);
        let next = sound.next(later).unwrap();
        assert_eq!(next.stretch, first.stretch + 1);
        assert_eq!(next.timestamp, first.timestamp + 960 + 48_000);
    }
}
