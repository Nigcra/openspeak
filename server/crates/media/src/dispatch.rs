//! Spreads the work over several shards, each on a core of its own: every WebRTC session
//! belongs to one shard. This task reads the socket and hands each datagram to the shard of its
//! session, and passes commands on.

use std::collections::HashMap;
use std::net::SocketAddr;
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};
use std::sync::{Arc, Mutex, RwLock};
use std::time::{Duration, Instant};

use openspeak_protocol::SessionId;
use tokio::net::UdpSocket;
use tokio::sync::mpsc;
use tracing::warn;

use crate::Command;
use crate::engine::{ShardCommand, Work};

/// Datagrams read in one go before looking at commands again.
const DATAGRAMS_PER_TURN: usize = 64;
/// Datagrams that may wait for a shard. Beyond, new ones are dropped, as the system does when a
/// socket is not read quickly enough: late sound is worth nothing, and memory is not endless.
const MAX_WAITING: usize = 4096;
/// As large as datagrams get: Windows reports an error for one that does not fit.
const MAX_DATAGRAM: usize = 65_536;
/// The log says at most this often that datagrams are dropped.
const WARN_EVERY: Duration = Duration::from_secs(10);

/// Which shard has which session, for the dispatcher to find it.
#[derive(Default)]
pub struct Directory {
    /// Where a session's datagrams come from.
    addresses: RwLock<HashMap<SocketAddr, usize>>,
    /// The ICE user name of each session's answer, which new paths ask for in STUN.
    ufrags: RwLock<HashMap<String, usize>>,
    /// Which shard each session went to, so that a second offer meets the first.
    sessions: Mutex<HashMap<SessionId, usize>>,
    /// Sessions in each shard, to give the next one to the emptiest.
    load: Vec<AtomicUsize>,
}

impl Directory {
    pub fn new(shards: usize) -> Self {
        Self { load: (0..shards).map(|_| AtomicUsize::new(0)).collect(), ..Self::default() }
    }

    /// The shard of a session, chosen now if it has none.
    fn assign(&self, session: SessionId) -> usize {
        let mut sessions = self.sessions.lock().expect("not poisoned");
        if let Some(&shard) = sessions.get(&session) {
            return shard;
        }
        let shard = self.emptiest();
        self.load[shard].fetch_add(1, Relaxed);
        sessions.insert(session, shard);
        shard
    }

    /// Where new paths of a session that has connected will ask for it.
    pub fn add_ufrag(&self, shard: usize, ufrag: String) {
        self.ufrags.write().expect("not poisoned").insert(ufrag, shard);
    }

    /// Forgets a session that has gone, or that never connected.
    pub fn remove_session(
        &self,
        session: SessionId,
        ufrag: Option<&str>,
        addresses: &[SocketAddr],
    ) {
        if let Some(shard) = self.sessions.lock().expect("not poisoned").remove(&session) {
            self.load[shard].fetch_sub(1, Relaxed);
        }
        if let Some(ufrag) = ufrag {
            self.ufrags.write().expect("not poisoned").remove(ufrag);
        }
        if !addresses.is_empty() {
            let mut known = self.addresses.write().expect("not poisoned");
            for address in addresses {
                known.remove(address);
            }
        }
    }

    pub fn add_address(&self, shard: usize, address: SocketAddr) {
        self.addresses.write().expect("not poisoned").insert(address, shard);
    }

    fn shard_of(&self, data: &[u8], source: SocketAddr) -> Option<usize> {
        if let Some(&shard) = self.addresses.read().expect("not poisoned").get(&source) {
            return Some(shard);
        }
        // A new path begins with a STUN request that names the session.
        let ufrag = stun_ufrag(data)?;
        self.ufrags.read().expect("not poisoned").get(ufrag).copied()
    }

    fn emptiest(&self) -> usize {
        (0..self.load.len()).min_by_key(|&i| self.load[i].load(Relaxed)).unwrap_or(0)
    }
}

/// The local user name in a STUN request: the part before the colon of USERNAME (RFC 8445,
/// 7.2.2), which is the receiver's.
fn stun_ufrag(data: &[u8]) -> Option<&str> {
    const MAGIC_COOKIE: [u8; 4] = [0x21, 0x12, 0xa4, 0x42];
    const USERNAME: u16 = 0x0006;
    if data.len() < 20 || data[0] & 0xc0 != 0 || data[4..8] != MAGIC_COOKIE {
        return None;
    }
    let mut at = 20;
    while at + 4 <= data.len() {
        let kind = u16::from_be_bytes([data[at], data[at + 1]]);
        let len = usize::from(u16::from_be_bytes([data[at + 2], data[at + 3]]));
        let value = data.get(at + 4..at + 4 + len)?;
        if kind == USERNAME {
            let name = std::str::from_utf8(value).ok()?;
            return name.split(':').next();
        }
        at += 4 + len.div_ceil(4) * 4;
    }
    None
}

/// What the dispatcher needs of each shard.
pub struct ShardInbox {
    pub commands: mpsc::UnboundedSender<ShardCommand>,
    pub work: mpsc::UnboundedSender<Work>,
    /// Datagrams in `work`; the shard takes off what it has handled.
    pub waiting: Arc<AtomicUsize>,
}

pub struct Dispatcher {
    pub socket: Arc<UdpSocket>,
    pub directory: Arc<Directory>,
    pub shards: Vec<ShardInbox>,
    pub warned: Option<Instant>,
}

impl Dispatcher {
    pub async fn run(mut self, mut commands: mpsc::UnboundedReceiver<Command>) {
        let mut buf = vec![0u8; MAX_DATAGRAM];
        let mut errors = 0;
        loop {
            tokio::select! {
                // Route changes go first so that nobody is heard after leaving.
                biased;
                command = commands.recv() => match command {
                    Some(command) => self.command(command),
                    None => return,
                },
                received = self.socket.recv_from(&mut buf) => match received {
                    Ok((len, source)) => {
                        errors = 0;
                        self.datagram(&buf[..len], source);
                        for _ in 1..DATAGRAMS_PER_TURN {
                            match self.socket.try_recv_from(&mut buf) {
                                Ok((len, source)) => self.datagram(&buf[..len], source),
                                Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => {}
                                Err(_) => break,
                            }
                        }
                    }
                    // Windows reports an ICMP "port unreachable" of an earlier
                    // send here. It says nothing about the socket itself.
                    Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => {}
                    // A single one may be about one datagram, and must not hold up the others.
                    Err(e) => {
                        errors += 1;
                        if errors > 10 {
                            warn!("reading from the media socket keeps failing: {e}");
                            tokio::time::sleep(Duration::from_millis(100)).await;
                        }
                    }
                },
            }
        }
    }

    fn datagram(&mut self, data: &[u8], source: SocketAddr) {
        let Some(index) = self.directory.shard_of(data, source) else { return };
        let shard = &self.shards[index];
        // Only this task adds to it, so it cannot get beyond the limit in between.
        if shard.waiting.load(Relaxed) >= MAX_WAITING {
            if self.warned.is_none_or(|at| at.elapsed() >= WARN_EVERY) {
                self.warned = Some(Instant::now());
                warn!("more voice and video arrives than can be handled, dropping some of it");
            }
            return;
        }
        shard.waiting.fetch_add(1, Relaxed);
        let _ = shard.work.send(Work::Datagram(data.to_vec(), source));
    }

    fn command(&self, command: Command) {
        match command {
            Command::Connect { session, offer, reply } => {
                let shard = self.directory.assign(session);
                let _ = self.shards[shard].commands.send(ShardCommand::Connect {
                    session,
                    offer,
                    reply,
                });
            }
            // Every shard has listeners who may hear the session, or that it may hear.
            Command::SetRoute { session, route } => {
                let route = Arc::new(route);
                for shard in &self.shards {
                    let route = route.clone();
                    let _ = shard.commands.send(ShardCommand::SetRoute { session, route });
                }
            }
            Command::Disconnect { session } => {
                for shard in &self.shards {
                    let _ = shard.commands.send(ShardCommand::Disconnect { session });
                }
            }
            Command::BotSound { session, payload } => {
                let shard = bot_shard(session, self.shards.len());
                let _ =
                    self.shards[shard].commands.send(ShardCommand::BotSound { session, payload });
            }
        }
    }
}

/// Bots have no media connection; the sound of each is handled by one shard.
fn bot_shard(session: SessionId, shards: usize) -> usize {
    session as usize % shards
}

#[cfg(test)]
mod tests {
    use super::*;

    fn stun_request(username: &str) -> Vec<u8> {
        let mut attrs = Vec::new();
        // Something before the user name, padded.
        attrs.extend([0x80, 0x2a, 0, 5, 1, 2, 3, 4, 5, 0, 0, 0]);
        attrs.extend(0x0006u16.to_be_bytes());
        attrs.extend((username.len() as u16).to_be_bytes());
        attrs.extend(username.as_bytes());
        attrs.resize(attrs.len().div_ceil(4) * 4, 0);
        let mut packet = vec![0x00, 0x01];
        packet.extend((attrs.len() as u16).to_be_bytes());
        packet.extend([0x21, 0x12, 0xa4, 0x42]);
        packet.extend([7; 12]);
        packet.extend(attrs);
        packet
    }

    #[test]
    fn stun_requests_name_the_receiver() {
        assert_eq!(stun_ufrag(&stun_request("srv1:cli2")), Some("srv1"));
        assert_eq!(stun_ufrag(&stun_request("abc")), Some("abc"));
    }

    #[test]
    fn other_datagrams_name_nobody() {
        // RTP starts with version 2.
        assert_eq!(stun_ufrag(&[0x80; 40]), None);
        assert_eq!(stun_ufrag(&[0; 10]), None);
        let mut cut = stun_request("srv1:cli2");
        cut.truncate(30);
        assert_eq!(stun_ufrag(&cut), None);
    }

    #[test]
    fn known_addresses_and_new_paths_find_their_shard() {
        let directory = Directory::new(3);
        directory.add_ufrag(2, "srv1".into());
        let from: SocketAddr = "10.0.0.5:4000".parse().unwrap();
        assert_eq!(directory.shard_of(&stun_request("srv1:x"), from), Some(2));
        assert_eq!(directory.shard_of(&[0x80; 40], from), None);
        directory.add_address(2, from);
        assert_eq!(directory.shard_of(&[0x80; 40], from), Some(2));
        directory.remove_session(9, Some("srv1"), &[from]);
        assert_eq!(directory.shard_of(&stun_request("srv1:x"), from), None);
        assert_eq!(directory.shard_of(&[0x80; 40], from), None);
    }

    #[test]
    fn new_sessions_go_to_the_emptiest_shard() {
        let directory = Directory::new(3);
        let first = directory.assign(1);
        let second = directory.assign(2);
        let third = directory.assign(3);
        let mut all = vec![first, second, third];
        all.sort_unstable();
        assert_eq!(all, [0, 1, 2]);
        // A second offer goes where the first went.
        assert_eq!(directory.assign(2), second);
        directory.remove_session(2, None, &[]);
        assert_eq!(directory.assign(4), second);
    }

    #[tokio::test]
    async fn only_so_many_datagrams_wait() {
        let socket = Arc::new(UdpSocket::bind("127.0.0.1:0").await.unwrap());
        let source: SocketAddr = "192.0.2.7:5000".parse().unwrap();
        let directory = Arc::new(Directory::new(1));
        directory.add_address(0, source);
        let (commands, _commands) = mpsc::unbounded_channel();
        let (work, mut waiting_work) = mpsc::unbounded_channel();
        let waiting = Arc::new(AtomicUsize::new(0));
        let inbox = ShardInbox { commands, work, waiting: waiting.clone() };
        let mut dispatcher = Dispatcher { socket, directory, shards: vec![inbox], warned: None };
        for _ in 0..MAX_WAITING + 100 {
            dispatcher.datagram(&[0; 20], source);
        }
        assert_eq!(waiting_work.len(), MAX_WAITING);
        // As soon as the shard has handled one, there is room again.
        waiting_work.recv().await.unwrap();
        waiting.fetch_sub(1, Relaxed);
        dispatcher.datagram(&[0; 20], source);
        assert_eq!(waiting_work.len(), MAX_WAITING);
    }
}
