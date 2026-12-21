//! What all made-up clients count together, for one scenario at a time.

use std::collections::BTreeMap;
use std::time::Duration;

use serde::Serialize;

/// Times from 0 to 1 s in steps of 0.1 ms, and everything above in one.
#[derive(Clone)]
pub struct Histogram {
    buckets: Vec<u64>,
    count: u64,
    max: Duration,
}

const STEP_US: u64 = 100;
const BUCKETS: usize = 10_000;

impl Default for Histogram {
    fn default() -> Self {
        Self { buckets: vec![0; BUCKETS + 1], count: 0, max: Duration::ZERO }
    }
}

impl Histogram {
    pub fn add(&mut self, value: Duration) {
        let bucket = (value.as_micros() as u64 / STEP_US).min(BUCKETS as u64) as usize;
        self.buckets[bucket] += 1;
        self.count += 1;
        self.max = self.max.max(value);
    }

    /// The upper end of the bucket that the share `q` of values does not exceed.
    pub fn quantile(&self, q: f64) -> Option<Duration> {
        if self.count == 0 {
            return None;
        }
        let wanted = ((self.count as f64 * q).ceil() as u64).max(1);
        let mut seen = 0;
        for (i, n) in self.buckets.iter().enumerate() {
            seen += n;
            if seen >= wanted {
                return Some(if i == BUCKETS {
                    self.max
                } else {
                    Duration::from_micros((i as u64 + 1) * STEP_US).min(self.max)
                });
            }
        }
        Some(self.max)
    }

    pub fn summary(&self) -> Option<Spread> {
        let ms = |q| self.quantile(q).map_or(0.0, |d| d.as_secs_f64() * 1000.0);
        (self.count > 0).then(|| Spread {
            median_ms: ms(0.5),
            p95_ms: ms(0.95),
            p99_ms: ms(0.99),
            max_ms: self.max.as_secs_f64() * 1000.0,
            count: self.count,
        })
    }
}

#[derive(Debug, Clone, Copy, Serialize)]
pub struct Spread {
    pub median_ms: f64,
    pub p95_ms: f64,
    pub p99_ms: f64,
    pub max_ms: f64,
    pub count: u64,
}

/// Everything counted by the clients. Reset at the start of every scenario.
#[derive(Default, Clone)]
pub struct Tally {
    /// From sending to receiving, through the server.
    pub delay: Histogram,
    /// How late the 20 ms timer of the speakers fired.
    pub timer_late: Histogram,
    /// From opening the WebSocket to the media connection being up.
    pub connect: Histogram,
    pub sent: u64,
    /// Copies the server should have delivered: for each packet sent, every listener that had
    /// been settled in the speaker's channel for a while.
    pub expected: u64,
    /// Those copies that arrived and were checked.
    pub received: u64,
    /// Arrived while the speaker or listener had just moved, so not checked.
    pub unsettled: u64,
    /// The same for the sound of screens, which the sharer sends to all who watch it.
    pub screen_sent: u64,
    pub screen_expected: u64,
    pub screen_received: u64,
    /// Of `screen_received`, what came on the streams for it rather than among the voices.
    pub screen_apart: u64,
    /// Voice that came on a stream for the sound of screens.
    pub misplaced: u64,
    /// Heard from a channel the listener was not in.
    pub leaks: u64,
    /// The server named another speaker than the one that sent it.
    pub wrong_source: u64,
    pub duplicates: u64,
    pub reordered: u64,
    /// Packets of one speaker missing between two that arrived.
    pub gaps: u64,
    /// Voice packets that were not of this run.
    pub foreign: u64,
    pub reconnects: u64,
    pub connect_failures: u64,
    /// Refusals and errors from the server, by code.
    pub errors: BTreeMap<String, u64>,
    /// The first few problems, described, to find them in the logs.
    pub examples: Vec<String>,
}

impl Tally {
    pub fn error(&mut self, code: impl Into<String>) {
        *self.errors.entry(code.into()).or_default() += 1;
    }

    pub fn example(&mut self, text: String) {
        if self.examples.len() < 20 {
            self.examples.push(text);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn quantiles_of_known_values() {
        let mut h = Histogram::default();
        for ms in 1..=100 {
            h.add(Duration::from_millis(ms));
        }
        let ms = |q| h.quantile(q).unwrap().as_millis();
        assert_eq!(ms(0.5), 50);
        assert_eq!(ms(0.99), 99);
        assert_eq!(ms(1.0), 100);
        h.add(Duration::from_secs(5));
        assert_eq!(h.quantile(1.0), Some(Duration::from_secs(5)));
    }

    #[test]
    fn nothing_has_no_quantile() {
        assert_eq!(Histogram::default().quantile(0.5), None);
        assert!(Histogram::default().summary().is_none());
    }
}
