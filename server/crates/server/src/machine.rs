//! How busy the server's process and its machine are: processor, memory and network.

use std::sync::Mutex;

use sysinfo::{
    MemoryRefreshKind, Networks, Pid, ProcessRefreshKind, ProcessesToUpdate, System,
    get_current_pid,
};

/// What [`Machine::read`] found. Totals only ever grow; the rest is the state right now.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Reading {
    /// Processor time the server has used since it started, over all cores.
    pub cpu_seconds: f64,
    /// Memory the server's process holds.
    pub memory_bytes: u64,
    /// Share of all cores of the machine that was busy, 0 to 1, between the last two
    /// readings with `cpu`. None before the second one.
    pub machine_cpu: Option<f64>,
    pub cores: usize,
    pub machine_memory_used: u64,
    pub machine_memory_total: u64,
    /// Over all network adapters but the loopback and those of containers. In a container,
    /// that is the traffic of the container.
    pub network_received: u64,
    pub network_sent: u64,
}

pub struct Machine {
    inner: Mutex<Inner>,
}

struct Inner {
    system: Option<System>,
    networks: Option<Networks>,
    pid: Option<Pid>,
    machine_cpu: Option<f64>,
    cpu_reads: u32,
}

impl Machine {
    pub fn new() -> Self {
        let system = System::new_with_specifics(sysinfo::RefreshKind::nothing())
            .inspect_err(|e| tracing::warn!("cannot measure processor and memory: {e}"))
            .ok();
        let networks = Networks::new_with_refreshed_list()
            .inspect_err(|e| tracing::warn!("cannot measure the network: {e}"))
            .ok();
        let pid = get_current_pid().ok();
        let inner = Inner { system, networks, pid, machine_cpu: None, cpu_reads: 0 };
        Self { inner: Mutex::new(inner) }
    }

    /// Measures now. With `cpu`, also how busy the machine's processor was since the last
    /// time with `cpu`: only the history asks for that, so that the interval stays even.
    pub fn read(&self, cpu: bool) -> Reading {
        let mut guard = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        let inner = &mut *guard;
        let mut reading = Reading::default();
        if let Some(system) = &mut inner.system {
            if cpu {
                system.refresh_cpu_usage();
                // The first refresh only sets the start.
                inner.cpu_reads = inner.cpu_reads.saturating_add(1);
                if inner.cpu_reads > 1 {
                    inner.machine_cpu = Some(f64::from(system.global_cpu_usage()) / 100.0);
                }
            }
            system.refresh_memory_specifics(MemoryRefreshKind::nothing().with_ram());
            reading.cores = system.cpus().len().max(1);
            reading.machine_memory_used = system.used_memory();
            reading.machine_memory_total = system.total_memory();
            if let Some(pid) = inner.pid {
                system.refresh_processes_specifics(
                    ProcessesToUpdate::Some(&[pid]),
                    false,
                    ProcessRefreshKind::nothing().with_cpu().with_memory(),
                );
                if let Some(process) = system.process(pid) {
                    reading.cpu_seconds = process.accumulated_cpu_time() as f64 / 1000.0;
                    reading.memory_bytes = process.memory();
                }
            }
        }
        reading.machine_cpu = inner.machine_cpu;
        if let Some(networks) = &mut inner.networks {
            networks.refresh(true);
            for (_, data) in networks.iter().filter(|(name, _)| counted(&name.to_string_lossy())) {
                reading.network_received += data.total_received();
                reading.network_sent += data.total_transmitted();
            }
        }
        reading
    }
}

/// Leaves out the loopback, and the bridges and virtual cables of containers, whose traffic
/// also passes a real adapter and would be counted twice.
fn counted(name: &str) -> bool {
    !["lo", "veth", "docker", "br-", "virbr", "cni", "flannel"]
        .iter()
        .any(|prefix| name.starts_with(prefix))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn leaves_out_loopback_and_containers() {
        assert!(counted("eth0"));
        assert!(counted("enp3s0"));
        assert!(counted("Ethernet"));
        assert!(!counted("lo"));
        assert!(!counted("docker0"));
        assert!(!counted("veth12ab"));
        assert!(!counted("br-1f2e"));
    }

    #[test]
    fn measures_this_process() {
        let machine = Machine::new();
        let first = machine.read(true);
        assert!(first.memory_bytes > 0, "{first:?}");
        assert!(first.cores >= 1);
        assert!(first.machine_memory_total >= first.machine_memory_used);
        assert_eq!(first.machine_cpu, None, "not before the second reading");
        // Some work, so that time passes on the processor.
        let mut x = 0u64;
        for i in 0..20_000_000u64 {
            x = x.wrapping_mul(31).wrapping_add(i);
        }
        std::hint::black_box(x);
        std::thread::sleep(sysinfo::MINIMUM_CPU_UPDATE_INTERVAL);
        let second = machine.read(true);
        assert!(second.cpu_seconds >= first.cpu_seconds);
        let busy = second.machine_cpu.expect("after the second reading");
        assert!((0.0..=1.0).contains(&busy), "{busy}");
        assert!(second.network_received >= first.network_received);
    }
}
