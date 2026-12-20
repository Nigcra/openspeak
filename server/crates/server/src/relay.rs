//! STUN and TURN on one UDP port, for clients that send each other files. STUN tells them their
//! public address, so that they can connect directly. If that fails, TURN relays their packets,
//! which stay encrypted between the two clients: the server cannot read them and keeps nothing.

use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr};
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
                let conn = Filtered {
                    socket,
                    advertised: self.advertised,
                    local: reachable(self.bind),
                    ports,
                    relayed: self.relayed.clone(),
                };
                return Ok((Arc::new(conn), SocketAddr::new(self.advertised, port)));
            }
        }
        Err(turn::Error::Other("all relay ports are in use".into()))
    }
}

/// Relays only to other relays of this server: both sides of a transfer get one, so that is
/// enough. Otherwise anyone logged in could reach whatever listens on the server itself or in
/// its network, or send to the internet in its name.
///
/// Such packets stay on this machine. By the advertised address they would come back through a
/// router or Docker, if at all, and then seem to come from there.
struct Filtered {
    socket: UdpSocket,
    /// Where relays are as clients know them, and as they reach each other here.
    advertised: IpAddr,
    local: IpAddr,
    ports: RangeInclusive<u16>,
    relayed: Arc<AtomicU64>,
}

impl Filtered {
    /// Where to send what is meant for `target`, if that is a relay.
    fn inside(&self, target: SocketAddr) -> Option<SocketAddr> {
        let relay = target.ip().to_canonical() == self.advertised.to_canonical()
            && self.ports.contains(&target.port());
        relay.then(|| SocketAddr::new(self.local, target.port()))
    }

    /// The relay a packet came from, as clients know it.
    fn outside(&self, source: SocketAddr) -> Option<SocketAddr> {
        let relay = source.ip().to_canonical() == self.local.to_canonical()
            && self.ports.contains(&source.port());
        relay.then(|| SocketAddr::new(self.advertised, source.port()))
    }
}

/// How sockets bound to `bind` reach each other.
fn reachable(bind: IpAddr) -> IpAddr {
    match bind {
        IpAddr::V4(ip) if ip.is_unspecified() => Ipv4Addr::LOCALHOST.into(),
        IpAddr::V6(ip) if ip.is_unspecified() => Ipv6Addr::LOCALHOST.into(),
        ip => ip,
    }
}

#[async_trait]
impl Conn for Filtered {
    /// The TURN server only uses `recv_from` and `send_to`, as a relay has many peers.
    async fn connect(&self, _addr: SocketAddr) -> webrtc_util::Result<()> {
        Err(webrtc_util::Error::Other("relays are not connected".into()))
    }
    async fn recv(&self, buf: &mut [u8]) -> webrtc_util::Result<usize> {
        Ok(self.recv_from(buf).await?.0)
    }
    async fn recv_from(&self, buf: &mut [u8]) -> webrtc_util::Result<(usize, SocketAddr)> {
        loop {
            let (size, source) = Conn::recv_from(&self.socket, buf).await?;
            if let Some(source) = self.outside(source) {
                return Ok((size, source));
            }
        }
    }
    async fn send(&self, _buf: &[u8]) -> webrtc_util::Result<usize> {
        Err(webrtc_util::Error::Other("relays are not connected".into()))
    }
    async fn send_to(&self, buf: &[u8], target: SocketAddr) -> webrtc_util::Result<usize> {
        let Some(target) = self.inside(target) else {
            // Dropped like any lost packet.
            return Ok(buf.len());
        };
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

    fn ports(advertised: &str) -> Ports {
        Ports {
            bind: Ipv4Addr::UNSPECIFIED.into(),
            advertised: advertised.parse().unwrap(),
            next: AtomicU16::new(0),
            ports: Some(39880..=39889),
            relayed: Arc::default(),
        }
    }

    #[tokio::test]
    async fn relays_reach_each_other_by_an_address_this_machine_does_not_have() {
        // As in a container, or behind a router.
        let ports = ports("203.0.113.7");
        let (a, a_addr) = ports.allocate_conn(true, 0).await.unwrap();
        let (b, b_addr) = ports.allocate_conn(true, 0).await.unwrap();
        assert_eq!(a_addr.ip(), ports.advertised);

        // Somebody who is no relay is not heard.
        let stranger = UdpSocket::bind("127.0.0.1:0").await.unwrap();
        stranger.send_to(b"stranger", ("127.0.0.1", b_addr.port())).await.unwrap();

        a.send_to(b"file", b_addr).await.unwrap();
        let mut buf = [0; 32];
        let received = tokio::time::timeout(Duration::from_secs(5), b.recv_from(&mut buf));
        let (size, source) = received.await.unwrap().unwrap();
        assert_eq!((&buf[..size], source), (&b"file"[..], a_addr));
        assert_eq!(ports.relayed.load(Ordering::Relaxed), 4);
    }

    #[tokio::test]
    async fn only_relays_are_reached() {
        let filtered = Filtered {
            socket: UdpSocket::bind("127.0.0.1:0").await.unwrap(),
            advertised: "192.168.1.5".parse().unwrap(),
            local: Ipv4Addr::LOCALHOST.into(),
            ports: 9880..=9889,
            relayed: Arc::default(),
        };
        let relay = "192.168.1.5:9885".parse().unwrap();
        assert_eq!(filtered.inside(relay), Some("127.0.0.1:9885".parse().unwrap()));
        for target in [
            "192.168.1.5:22",
            "192.168.1.6:9885",
            "127.0.0.1:9885",
            "10.0.0.1:53",
            "169.254.169.254:80",
            "8.8.8.8:53",
            "8.8.8.8:9885",
            "[64:ff9b::808:808]:53",
            "[::ffff:127.0.0.1]:9885",
            "[2001:4860:4860::8888]:53",
        ] {
            assert_eq!(filtered.inside(target.parse().unwrap()), None, "{target}");
        }
    }
}
