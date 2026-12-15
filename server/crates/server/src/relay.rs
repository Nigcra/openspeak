//! STUN and TURN on one UDP port, for clients that send each other files. STUN tells them their
//! public address, so that they can connect directly. If that fails, TURN relays their packets,
//! which stay encrypted between the two clients: the server cannot read them and keeps nothing.

use std::net::{IpAddr, SocketAddr};
use std::ops::RangeInclusive;
use std::sync::Arc;
use std::sync::atomic::{AtomicU16, AtomicU64, Ordering};
use std::time::Duration;

use async_trait::async_trait;
use openspeak_protocol::IceServer;
use tokio::net::UdpSocket;
use turn::auth::{LongTermAuthHandler, generate_long_term_credentials};
use turn::relay::RelayAddressGenerator;
use turn::server::Server;
use turn::server::config::{ConnConfig, ServerConfig};
use webrtc_util::Conn;

type Result<T> = std::result::Result<T, turn::Error>;

/// How long credentials for the relay are valid. A transfer that takes longer loses the relay,
/// but not a direct connection.
const CREDENTIALS_LIFETIME: Duration = Duration::from_secs(6 * 60 * 60);

pub struct Relay {
    _server: Server,
    secret: String,
    address: SocketAddr,
    relaying: bool,
    relayed: Arc<AtomicU64>,
}

impl Relay {
    /// Answers STUN on `socket`, which clients reach at `advertised`. Relays only with `ports`,
    /// on the IP address of `socket`.
    pub async fn start(
        socket: UdpSocket,
        advertised: SocketAddr,
        ports: Option<RangeInclusive<u16>>,
    ) -> anyhow::Result<Self> {
        let mut random = [0; 32];
        getrandom::fill(&mut random)?;
        let secret: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let relaying = ports.is_some();
        let relayed = Arc::new(AtomicU64::new(0));
        let generator = Ports {
            relayed: relayed.clone(),
            bind: socket.local_addr()?.ip(),
            advertised: advertised.ip(),
            next: AtomicU16::new(0),
            ports,
        };
        let server = Server::new(ServerConfig {
            conn_configs: vec![ConnConfig {
                conn: Arc::new(socket),
                relay_addr_generator: Box::new(generator),
            }],
            realm: "openspeak".into(),
            auth_handler: Arc::new(LongTermAuthHandler::new(secret.clone())),
            channel_bind_timeout: Duration::ZERO,
            alloc_close_notify: None,
        })
        .await?;
        Ok(Self { _server: server, secret, address: advertised, relaying, relayed })
    }

    /// Bytes sent on by the relay since the start, of encrypted files.
    pub fn relayed_bytes(&self) -> u64 {
        self.relayed.load(Ordering::Relaxed)
    }

    /// What a client needs to connect to another one, with new credentials for the relay.
    pub fn ice(&self) -> Vec<IceServer> {
        let credentials = self
            .relaying
            .then(|| generate_long_term_credentials(&self.secret, CREDENTIALS_LIFETIME).ok())
            .flatten();
        let (username, credential) = credentials.unzip();
        vec![IceServer { address: self.address.to_string(), username, credential }]
    }
}

/// Opens a relay on one of `ports`, and none if they are missing.
struct Ports {
    bind: IpAddr,
    advertised: IpAddr,
    next: AtomicU16,
    ports: Option<RangeInclusive<u16>>,
    relayed: Arc<AtomicU64>,
}

#[async_trait]
impl RelayAddressGenerator for Ports {
    fn validate(&self) -> Result<()> {
        Ok(())
    }

    fn supports_family(&self, use_ipv4: bool) -> bool {
        self.advertised.is_ipv4() == use_ipv4
    }

    async fn allocate_conn(
        &self,
        use_ipv4: bool,
        _requested_port: u16,
    ) -> Result<(Arc<dyn Conn + Send + Sync>, SocketAddr)> {
        let Some(ports) = self.ports.clone().filter(|_| self.supports_family(use_ipv4)) else {
            return Err(turn::Error::Other("this server does not relay".into()));
        };
        let count = ports.end() - ports.start() + 1;
        // Round robin, so that a port that has just been closed is not used again at once.
        for _ in 0..count {
            let port = ports.start() + self.next.fetch_add(1, Ordering::Relaxed) % count;
            if let Ok(socket) = UdpSocket::bind((self.bind, port)).await {
                let relays = (self.advertised, ports.clone());
                let conn = Filtered { socket, relays, relayed: self.relayed.clone() };
                return Ok((Arc::new(conn), SocketAddr::new(self.advertised, port)));
            }
        }
        Err(turn::Error::Other("all relay ports are in use".into()))
    }
}

/// Relays only to other relays of this server and to public addresses. Otherwise anyone
/// logged in could reach whatever listens on the server itself or in its local network.
struct Filtered {
    socket: UdpSocket,
    relays: (IpAddr, RangeInclusive<u16>),
    relayed: Arc<AtomicU64>,
}

impl Filtered {
    fn allowed(&self, target: SocketAddr) -> bool {
        let (ip, ports) = &self.relays;
        (target.ip() == *ip && ports.contains(&target.port())) || public(target.ip())
    }
}

fn public(ip: IpAddr) -> bool {
    match ip.to_canonical() {
        IpAddr::V4(ip) => {
            let [a, b, ..] = ip.octets();
            !(ip.is_private()
                || ip.is_loopback()
                || ip.is_link_local()
                || ip.is_unspecified()
                || ip.is_broadcast()
                || ip.is_multicast()
                || ip.is_documentation()
                // Shared address space of carriers, and 240/4.
                || (a == 100 && (64..128).contains(&b))
                || a >= 240
                || a == 0)
        }
        IpAddr::V6(ip) => {
            let first = ip.segments()[0];
            !(ip.is_loopback()
                || ip.is_unspecified()
                || ip.is_multicast()
                || (first & 0xfe00) == 0xfc00 // unique local
                || (first & 0xffc0) == 0xfe80) // link local
        }
    }
}

#[async_trait]
impl Conn for Filtered {
    async fn connect(&self, addr: SocketAddr) -> webrtc_util::Result<()> {
        if !self.allowed(addr) {
            return Err(webrtc_util::Error::Other("not allowed to relay there".into()));
        }
        Conn::connect(&self.socket, addr).await
    }
    async fn recv(&self, buf: &mut [u8]) -> webrtc_util::Result<usize> {
        Conn::recv(&self.socket, buf).await
    }
    async fn recv_from(&self, buf: &mut [u8]) -> webrtc_util::Result<(usize, SocketAddr)> {
        Conn::recv_from(&self.socket, buf).await
    }
    async fn send(&self, buf: &[u8]) -> webrtc_util::Result<usize> {
        match Conn::remote_addr(&self.socket) {
            Some(addr) if self.allowed(addr) => {
                self.relayed.fetch_add(buf.len() as u64, Ordering::Relaxed);
                Conn::send(&self.socket, buf).await
            }
            _ => Ok(buf.len()),
        }
    }
    async fn send_to(&self, buf: &[u8], target: SocketAddr) -> webrtc_util::Result<usize> {
        if !self.allowed(target) {
            // Dropped like any lost packet.
            return Ok(buf.len());
        }
        self.relayed.fetch_add(buf.len() as u64, Ordering::Relaxed);
        Conn::send_to(&self.socket, buf, target).await
    }
    fn local_addr(&self) -> webrtc_util::Result<SocketAddr> {
        Conn::local_addr(&self.socket)
    }
    fn remote_addr(&self) -> Option<SocketAddr> {
        Conn::remote_addr(&self.socket)
    }
    async fn close(&self) -> webrtc_util::Result<()> {
        Conn::close(&self.socket).await
    }
    fn as_any(&self) -> &(dyn std::any::Any + Send + Sync) {
        self
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_relays_and_public_addresses_are_reached() {
        let conn = |ip: &str, port| SocketAddr::new(ip.parse().unwrap(), port);
        let socket = std::net::UdpSocket::bind("127.0.0.1:0").unwrap();
        socket.set_nonblocking(true).unwrap();
        let _rt = tokio::runtime::Builder::new_current_thread().enable_io().build().unwrap();
        let _guard = _rt.enter();
        let filtered = Filtered {
            socket: UdpSocket::from_std(socket).unwrap(),
            relays: ("192.168.1.5".parse().unwrap(), 9880..=9889),
            relayed: Arc::default(),
        };
        for (target, allowed) in [
            (conn("192.168.1.5", 9885), true),
            (conn("192.168.1.5", 22), false),
            (conn("192.168.1.6", 9885), false),
            (conn("127.0.0.1", 9885), false),
            (conn("10.0.0.1", 53), false),
            (conn("100.64.0.1", 53), false),
            (conn("169.254.169.254", 80), false),
            (conn("::1", 53), false),
            (conn("::ffff:127.0.0.1", 53), false),
            (conn("fd00::1", 53), false),
            (conn("fe80::1", 53), false),
            (conn("8.8.8.8", 53), true),
            (conn("2001:4860:4860::8888", 53), true),
        ] {
            assert_eq!(filtered.allowed(target), allowed, "{target}");
        }
    }
}
