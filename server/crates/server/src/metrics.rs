//! Numbers about the server, never about what people say or who they are: for Prometheus at
//! `/metrics`, and as a short history for the web interface.

use std::collections::VecDeque;
use std::fmt::Write;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use openspeak_media::FORWARD_BUCKETS;
use serde::Serialize;

use crate::machine::Reading;
use crate::server::Server;

/// How much the web interface's history keeps.
const HISTORY: Duration = Duration::from_secs(60 * 60);

/// Events counted by the server itself.
#[derive(Default)]
pub struct Counters {
    pub failed_logins: AtomicU64,
    pub kicks: AtomicU64,
    pub bans: AtomicU64,
}

/// Who and what is there right now.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Counts {
    pub people: usize,
    pub bots: usize,
    pub sharing: usize,
    pub channels: usize,
}

/// Everything that only ever grows, read at one moment.
#[derive(Clone, Copy, Default)]
struct Totals {
    voice_in: u64,
    voice_out: u64,
    voice_lost: u64,
    screen_bytes: u64,
    relay_bytes: u64,
    failed_logins: u64,
    forwarded: [u64; FORWARD_BUCKETS.len() + 1],
    machine: Reading,
}

/// One point of the history, about the interval before `time`.
#[derive(Debug, Clone, Copy, Serialize, PartialEq)]
pub struct Sample {
    /// Seconds since 1970.
    pub time: u64,
    pub people: usize,
    pub bots: usize,
    pub voice_in_per_second: f64,
    pub voice_out_per_second: f64,
    /// Refused, or not delivered because a listener had no free stream.
    pub voice_lost_per_second: f64,
    /// 99 % of voice packets were passed on within this, at most. None without packets.
    pub forward_p99_ms: Option<f64>,
    /// Screens sent out, in kbit/s.
    pub screen_kbps: f64,
    /// Files through the relay, in kbit/s.
    pub relay_kbps: f64,
    pub failed_logins: u64,
    /// Processor of the server, in percent of all cores of the machine.
    pub cpu_percent: f64,
    /// Processor of the whole machine, in percent of all cores. None at first.
    pub machine_cpu_percent: Option<f64>,
    /// Memory the server holds, in MB.
    pub memory_mb: f64,
    pub machine_memory_used_mb: f64,
    pub machine_memory_total_mb: f64,
    /// Over the network adapters, in Mbit/s.
    pub network_in_mbps: f64,
    pub network_out_mbps: f64,
}

const MB: f64 = 1_000_000.0;

pub struct History {
    pub interval: Duration,
    samples: Mutex<VecDeque<Sample>>,
    last: Mutex<Option<(Instant, Totals)>>,
}

impl History {
    pub fn new(interval: Duration) -> Self {
        Self { interval, samples: Mutex::default(), last: Mutex::default() }
    }

    pub fn samples(&self) -> Vec<Sample> {
        self.samples.lock().unwrap_or_else(|e| e.into_inner()).iter().copied().collect()
    }

    /// Adds a sample of what happened since the last call.
    pub fn sample(&self, server: &Server) {
        let at = Instant::now();
        let now = totals(server, server.machine.read(true));
        let counts = server.hub.counts();
        let before = self.last.lock().unwrap_or_else(|e| e.into_inner()).replace((at, now));
        let Some((since, before)) = before else { return };
        // As long as it really took, which a busy machine may stretch.
        let seconds = at.duration_since(since).as_secs_f64().max(0.001);
        let rate = |now: u64, before: u64| now.saturating_sub(before) as f64 / seconds;
        let forwarded: [u64; FORWARD_BUCKETS.len() + 1] =
            std::array::from_fn(|i| now.forwarded[i].saturating_sub(before.forwarded[i]));
        let sample = Sample {
            time: SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs()),
            people: counts.people,
            bots: counts.bots,
            voice_in_per_second: rate(now.voice_in, before.voice_in),
            voice_out_per_second: rate(now.voice_out, before.voice_out),
            voice_lost_per_second: rate(now.voice_lost, before.voice_lost),
            forward_p99_ms: percentile(&forwarded, 0.99).map(|micros| micros as f64 / 1000.0),
            screen_kbps: rate(now.screen_bytes, before.screen_bytes) * 8.0 / 1000.0,
            relay_kbps: rate(now.relay_bytes, before.relay_bytes) * 8.0 / 1000.0,
            failed_logins: now.failed_logins.saturating_sub(before.failed_logins),
            cpu_percent: (now.machine.cpu_seconds - before.machine.cpu_seconds).max(0.0)
                / seconds
                / now.machine.cores.max(1) as f64
                * 100.0,
            machine_cpu_percent: now.machine.machine_cpu.map(|share| share * 100.0),
            memory_mb: now.machine.memory_bytes as f64 / MB,
            machine_memory_used_mb: now.machine.machine_memory_used as f64 / MB,
            machine_memory_total_mb: now.machine.machine_memory_total as f64 / MB,
            network_in_mbps: rate(now.machine.network_received, before.machine.network_received)
                * 8.0
                / MB,
            network_out_mbps: rate(now.machine.network_sent, before.machine.network_sent) * 8.0
                / MB,
        };
        let mut samples = self.samples.lock().unwrap_or_else(|e| e.into_inner());
        if samples.len() as f64 >= HISTORY.as_secs_f64() / self.interval.as_secs_f64() {
            samples.pop_front();
        }
        samples.push_back(sample);
    }
}

/// The upper bound of the bucket in which `share` of the packets are reached, from cumulative
/// counts. Beyond the last bound, that bound.
fn percentile(cumulative: &[u64; FORWARD_BUCKETS.len() + 1], share: f64) -> Option<u64> {
    let all = *cumulative.last()?;
    if all == 0 {
        return None;
    }
    let wanted = (all as f64 * share).ceil() as u64;
    let bucket = cumulative.iter().position(|&n| n >= wanted)?;
    Some(FORWARD_BUCKETS[bucket.min(FORWARD_BUCKETS.len() - 1)])
}

fn totals(server: &Server, machine: Reading) -> Totals {
    let media = server.hub.media().stats();
    Totals {
        voice_in: media.packets_in.load(Relaxed),
        voice_out: media.packets_out.load(Relaxed),
        voice_lost: media.packets_rejected.load(Relaxed) + media.packets_no_slot.load(Relaxed),
        screen_bytes: media.screen_bytes_out.load(Relaxed),
        relay_bytes: server.hub.relayed_bytes(),
        failed_logins: server.counters.failed_logins.load(Relaxed),
        forwarded: media.forward_histogram(),
        machine,
    }
}

/// The text format of Prometheus.
pub fn prometheus(server: &Server) -> String {
    let media = server.hub.media().stats();
    let counts = server.hub.counts();
    let mut out = String::new();
    let mut add = |name: &str, kind: &str, help: &str, value: &dyn std::fmt::Display| {
        let _ = write!(
            out,
            "# HELP openspeak_{name} {help}\n# TYPE openspeak_{name} {kind}\nopenspeak_{name} {value}\n"
        );
    };
    let load = |a: &AtomicU64| a.load(Relaxed);
    add("users", "gauge", "People and bots connected.", &(counts.people + counts.bots));
    add("people", "gauge", "People connected.", &counts.people);
    add("bots", "gauge", "Bots connected.", &counts.bots);
    add("channels", "gauge", "Channels, temporary ones included.", &counts.channels);
    add("screens_shared", "gauge", "Screens being shared.", &counts.sharing);
    add(
        "uptime_seconds",
        "gauge",
        "Seconds since the server started.",
        &server.started.elapsed().as_secs(),
    );
    add(
        "voice_packets_received_total",
        "counter",
        "Voice packets received.",
        &load(&media.packets_in),
    );
    add(
        "voice_packets_sent_total",
        "counter",
        "Voice packets sent to listeners.",
        &load(&media.packets_out),
    );
    add(
        "voice_packets_rejected_total",
        "counter",
        "Voice packets refused for their size or rate.",
        &load(&media.packets_rejected),
    );
    add(
        "voice_packets_no_slot_total",
        "counter",
        "Voice packets not delivered because the listener had no free stream.",
        &load(&media.packets_no_slot),
    );
    add(
        "screen_sound_packets_no_slot_total",
        "counter",
        "Packets of the sound of screens not delivered because the listener had no free stream.",
        &load(&media.screen_sound_no_slot),
    );
    add(
        "screen_bytes_received_total",
        "counter",
        "Bytes of shared screens received.",
        &load(&media.screen_bytes_in),
    );
    add(
        "screen_bytes_sent_total",
        "counter",
        "Bytes of shared screens sent to viewers.",
        &load(&media.screen_bytes_out),
    );
    add(
        "screen_packets_rejected_total",
        "counter",
        "Packets of shared screens, their sound included, refused for their size or rate.",
        &load(&media.screen_packets_rejected),
    );
    add(
        "relay_bytes_total",
        "counter",
        "Bytes of files passed on by the relay.",
        &server.hub.relayed_bytes(),
    );
    add(
        "failed_logins_total",
        "counter",
        "Logins refused for a wrong password or key.",
        &load(&server.counters.failed_logins),
    );
    add("kicks_total", "counter", "People removed from the server.", &load(&server.counters.kicks));
    add("bans_total", "counter", "Bans given.", &load(&server.counters.bans));

    let machine = server.machine.read(false);
    add(
        "process_cpu_seconds_total",
        "counter",
        "Processor time used by the server, over all cores.",
        &machine.cpu_seconds,
    );
    add(
        "process_resident_memory_bytes",
        "gauge",
        "Memory held by the server's process.",
        &machine.memory_bytes,
    );
    add("machine_cpu_cores", "gauge", "Logical processor cores of the machine.", &machine.cores);
    add(
        "machine_cpu_usage_ratio",
        "gauge",
        "Share of all cores of the machine that was busy between the last two samples of the history.",
        &machine.machine_cpu.unwrap_or(0.0),
    );
    add(
        "machine_memory_used_bytes",
        "gauge",
        "Memory in use on the machine.",
        &machine.machine_memory_used,
    );
    add(
        "machine_memory_total_bytes",
        "gauge",
        "Memory of the machine.",
        &machine.machine_memory_total,
    );
    add(
        "network_received_bytes_total",
        "counter",
        "Bytes received by the network adapters; in a container, by the container.",
        &machine.network_received,
    );
    add(
        "network_sent_bytes_total",
        "counter",
        "Bytes sent by the network adapters; in a container, by the container.",
        &machine.network_sent,
    );
    let seconds = |micros: u64| micros as f64 / 1e6;
    add(
        "voice_forward_seconds_max",
        "gauge",
        "Longest time needed to pass on a voice packet since the start.",
        &seconds(load(&media.forward_micros_max)),
    );

    let name = "openspeak_voice_forward_seconds";
    let _ = writeln!(
        out,
        "# HELP {name} Time from receiving a voice packet to having sent every copy of it."
    );
    let _ = writeln!(out, "# TYPE {name} histogram");
    let histogram = media.forward_histogram();
    for (bound, count) in FORWARD_BUCKETS.iter().zip(histogram) {
        let _ = writeln!(out, "{name}_bucket{{le=\"{}\"}} {count}", seconds(*bound));
    }
    let all = histogram[FORWARD_BUCKETS.len()];
    let _ = writeln!(out, "{name}_bucket{{le=\"+Inf\"}} {all}");
    let _ = writeln!(out, "{name}_sum {}", seconds(load(&media.forward_micros_total)));
    let _ = writeln!(out, "{name}_count {all}");

    let _ = writeln!(out, "# HELP openspeak_build_info The version of the server.");
    let _ = writeln!(out, "# TYPE openspeak_build_info gauge");
    let _ = writeln!(out, "openspeak_build_info{{version=\"{}\"}} 1", env!("CARGO_PKG_VERSION"));
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn percentiles_are_the_bound_of_their_bucket() {
        let mut buckets = [0; FORWARD_BUCKETS.len() + 1];
        assert_eq!(percentile(&buckets, 0.99), None);
        // 98 packets within 100 µs, 2 within 1 ms.
        for (i, count) in buckets.iter_mut().enumerate() {
            *count = if i < 1 {
                0
            } else if i < 4 {
                98
            } else {
                100
            };
        }
        assert_eq!(percentile(&buckets, 0.5), Some(100));
        assert_eq!(percentile(&buckets, 0.99), Some(1_000));
        let slow = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5];
        assert_eq!(percentile(&slow, 0.99), Some(50_000), "beyond the last bound");
    }
}
