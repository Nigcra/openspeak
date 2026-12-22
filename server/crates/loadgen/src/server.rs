//! What the server itself says about its load: `/metrics`, and over SSH the CPU and memory of its
//! container and the UDP errors of the kernel.

use std::collections::BTreeMap;
use std::process::Stdio;
use std::sync::{Arc, Mutex};

use anyhow::{Context, Result};
use serde::Serialize;
use tokio::io::{AsyncBufReadExt, BufReader};
use tokio::process::{Child, Command};

use crate::net::Target;

/// The counters of `/metrics` that matter here, at one moment.
#[derive(Debug, Clone, Default)]
pub struct Metrics {
    values: BTreeMap<String, f64>,
    /// Cumulative, by upper bound in seconds.
    forward_buckets: Vec<(f64, f64)>,
}

impl Metrics {
    pub async fn fetch(target: &Target, token: Option<&str>) -> Result<Self> {
        Ok(Self::parse(&target.get("/metrics", token).await?))
    }

    fn parse(text: &str) -> Self {
        let mut metrics = Self::default();
        for line in text.lines().filter(|l| !l.starts_with('#')) {
            let Some((name, value)) = line.rsplit_once(' ') else { continue };
            let Ok(value) = value.parse::<f64>() else { continue };
            if let Some(bound) = name
                .strip_prefix("openspeak_voice_forward_seconds_bucket{le=\"")
                .and_then(|b| b.strip_suffix("\"}"))
            {
                let bound =
                    if bound == "+Inf" { f64::INFINITY } else { bound.parse().unwrap_or(0.0) };
                metrics.forward_buckets.push((bound, value));
            } else if let Some(name) = name.strip_prefix("openspeak_") {
                metrics.values.insert(name.to_owned(), value);
            }
        }
        metrics
    }

    fn value(&self, name: &str) -> f64 {
        self.values.get(name).copied().unwrap_or(0.0)
    }

    /// What happened between `before` and `self`.
    pub fn since(&self, before: &Self) -> ServerDelta {
        let delta = |name: &str| (self.value(name) - before.value(name)).max(0.0) as u64;
        let buckets: Vec<_> = self
            .forward_buckets
            .iter()
            .map(|(bound, n)| {
                let earlier = before
                    .forward_buckets
                    .iter()
                    .find(|(b, _)| b == bound)
                    .map_or(0.0, |(_, n)| *n);
                (*bound, n - earlier)
            })
            .collect();
        let quantile = |q: f64| {
            let total = buckets.last()?.1;
            (total > 0.0)
                .then(|| buckets.iter().find(|(_, n)| *n >= total * q).map(|(b, _)| *b * 1000.0))
                .flatten()
        };
        ServerDelta {
            packets_in: delta("voice_packets_received_total"),
            packets_out: delta("voice_packets_sent_total"),
            rejected: delta("voice_packets_rejected_total"),
            no_slot: delta("voice_packets_no_slot_total"),
            screen_no_slot: delta("screen_sound_packets_no_slot_total"),
            forward_p50_ms_at_most: quantile(0.5),
            forward_p99_ms_at_most: quantile(0.99),
            forward_max_ms_since_start: self.value("voice_forward_seconds_max") * 1000.0,
            users: self.value("users") as u64,
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct ServerDelta {
    pub packets_in: u64,
    pub packets_out: u64,
    pub rejected: u64,
    pub no_slot: u64,
    pub screen_no_slot: u64,
    /// The upper bound of the bucket; the server only counts in buckets.
    pub forward_p50_ms_at_most: Option<f64>,
    pub forward_p99_ms_at_most: Option<f64>,
    pub forward_max_ms_since_start: f64,
    pub users: u64,
}

/// One reading of the machine of the server.
#[derive(Debug, Clone, Copy, Default, Serialize)]
pub struct Reading {
    pub cpu_percent: f64,
    pub memory_mib: f64,
    pub udp_receive_errors: u64,
    pub udp_send_errors: u64,
    pub udp_in_errors: u64,
}

/// Reads the machine of the server over SSH every few seconds, for as long as it lives.
pub struct Watch {
    _child: Child,
    readings: Arc<Mutex<Vec<Reading>>>,
}

impl Watch {
    /// `ssh` is everything between `ssh` and the command, like `-i key root@host`.
    pub fn start(ssh: &[String], container: &str) -> Result<Self> {
        // The image has no shell, so the kernel's numbers are read through the process from
        // outside, whose number is another one after a restart. One line per reading: CPU %, memory, then the two Udp lines of snmp.
        let script = format!(
            "while true; do \
               pid=$(docker inspect -f '{{{{.State.Pid}}}}' {container}); \
               s=$(docker stats --no-stream --format '{{{{.CPUPerc}}}} {{{{.MemUsage}}}}' {container}); \
               u=$(grep '^Udp:' /proc/$pid/net/snmp | tr '\\n' ' '); \
               echo \"R $s | $u\"; sleep 3; \
             done"
        );
        let mut child = Command::new("ssh")
            .args(ssh)
            .arg(script)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .kill_on_drop(true)
            .spawn()
            .context("ssh")?;
        let stdout = child.stdout.take().context("no output")?;
        let readings = Arc::new(Mutex::new(Vec::new()));
        let store = readings.clone();
        tokio::spawn(async move {
            let mut lines = BufReader::new(stdout).lines();
            while let Ok(Some(line)) = lines.next_line().await {
                if let Some(reading) = parse_reading(&line) {
                    store.lock().expect("not poisoned").push(reading);
                }
            }
        });
        Ok(Self { _child: child, readings })
    }

    /// Readings taken so far; clears them.
    pub fn take(&self) -> Vec<Reading> {
        std::mem::take(&mut *self.readings.lock().expect("not poisoned"))
    }
}

/// `R 12.34% 45.6MiB / 3.8GiB | Udp: InDatagrams … Udp: 123 …`
fn parse_reading(line: &str) -> Option<Reading> {
    let (stats, udp) = line.strip_prefix("R ")?.split_once(" | ")?;
    let mut stats = stats.split_whitespace();
    let cpu_percent = stats.next()?.trim_end_matches('%').parse().ok()?;
    let memory_mib = mebibytes(stats.next()?)?;
    let parts: Vec<_> = udp.split("Udp:").map(str::split_whitespace).collect();
    let (names, values): (Vec<_>, Vec<_>) = match parts.as_slice() {
        [_, names, values] => (names.clone().collect(), values.clone().collect()),
        _ => return None,
    };
    let field = |name: &str| {
        names.iter().position(|n| *n == name).and_then(|i| values.get(i)?.parse().ok())
    };
    Some(Reading {
        cpu_percent,
        memory_mib,
        udp_receive_errors: field("RcvbufErrors").unwrap_or(0),
        udp_send_errors: field("SndbufErrors").unwrap_or(0),
        udp_in_errors: field("InErrors").unwrap_or(0),
    })
}

fn mebibytes(text: &str) -> Option<f64> {
    let units =
        [("GiB", 1024.0), ("MiB", 1.0), ("KiB", 1.0 / 1024.0), ("B", 1.0 / 1024.0 / 1024.0)];
    units.iter().find_map(|(unit, factor)| {
        text.strip_suffix(unit).and_then(|n| n.parse::<f64>().ok()).map(|n| n * factor)
    })
}

/// Runs a command on the server's machine and waits for it.
pub async fn remote(ssh: &[String], command: &str) -> Result<()> {
    let status = Command::new("ssh").args(ssh).arg(command).stdin(Stdio::null()).status().await?;
    anyhow::ensure!(status.success(), "`{command}` failed: {status}");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn readings_are_understood() {
        let line = "R 12.50% 45.5MiB / 3.83GiB | Udp: InDatagrams NoPorts InErrors OutDatagrams \
                    RcvbufErrors SndbufErrors InCsumErrors IgnoredMulti MemErrors \
                    Udp: 100 0 7 90 5 2 0 0 0 ";
        let r = parse_reading(line).unwrap();
        assert_eq!(r.cpu_percent, 12.5);
        assert_eq!(r.memory_mib, 45.5);
        assert_eq!((r.udp_in_errors, r.udp_receive_errors, r.udp_send_errors), (7, 5, 2));
    }

    #[test]
    fn metrics_give_differences_and_quantiles() {
        let before = Metrics::parse(
            "openspeak_voice_packets_no_slot_total 10\n\
             openspeak_voice_forward_seconds_bucket{le=\"0.0001\"} 0\n\
             openspeak_voice_forward_seconds_bucket{le=\"0.001\"} 0\n\
             openspeak_voice_forward_seconds_bucket{le=\"+Inf\"} 0\n",
        );
        let after = Metrics::parse(
            "# HELP x\nopenspeak_voice_packets_no_slot_total 25\nopenspeak_users 100\n\
             openspeak_voice_forward_seconds_bucket{le=\"0.0001\"} 90\n\
             openspeak_voice_forward_seconds_bucket{le=\"0.001\"} 100\n\
             openspeak_voice_forward_seconds_bucket{le=\"+Inf\"} 100\n",
        );
        let d = after.since(&before);
        assert_eq!((d.no_slot, d.users), (15, 100));
        assert_eq!(d.forward_p50_ms_at_most, Some(0.1));
        assert_eq!(d.forward_p99_ms_at_most, Some(1.0));
    }
}
