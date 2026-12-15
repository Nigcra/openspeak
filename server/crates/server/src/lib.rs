//! Control plane: accepts WebSocket connections and drives the media plane.

pub mod access;
mod api;
mod hub;
pub mod password;
mod refusal;
mod relay;
mod server;
mod session;
pub mod store;
mod text;
mod web;

use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;

use axum::Router;
use axum::extract::{ConnectInfo, FromRequestParts, State, WebSocketUpgrade};
use axum::http::request::Parts;
use axum::response::Response;
use axum::routing::get;
use openspeak_media::{MediaEvent, MediaHandle};
use tokio::net::UdpSocket;

use crate::server::Server;
pub use crate::server::{Config, FileRelay, new_bot_key};

/// Large enough for any SDP offer, small enough to be harmless.
const MAX_MESSAGE_BYTES: usize = 64 * 1024;

/// Starts the media plane on `socket` and returns the HTTP application. It has to be
/// served with [`ConnectInfo`], as bans and login limits need the client's address.
pub async fn app(
    config: Config,
    socket: UdpSocket,
    advertised: SocketAddr,
) -> anyhow::Result<Router> {
    let (media, mut events) = MediaHandle::start(socket, advertised, config.max_screen_kbps);
    let server = Server::start(config, media).await?;

    let on_event = server.clone();
    tokio::spawn(async move {
        while let Some(MediaEvent::Lost(session)) = events.recv().await {
            on_event.hub.remove(session);
        }
    });

    Ok(Router::new()
        .route("/healthz", get(|| async { "ok" }))
        .route("/metrics", get(metrics))
        .route("/ws", get(upgrade))
        .nest("/api/v1", api::routes())
        .merge(web::routes())
        .with_state(server))
}

async fn upgrade(
    ws: WebSocketUpgrade,
    ClientIp(ip): ClientIp,
    State(server): State<Arc<Server>>,
) -> Response {
    ws.max_message_size(MAX_MESSAGE_BYTES)
        .max_frame_size(MAX_MESSAGE_BYTES)
        .on_upgrade(move |socket| session::run(socket, server, ip))
}

/// Where a request comes from, seen through the trusted proxy if there is one.
struct ClientIp(IpAddr);

impl FromRequestParts<Arc<Server>> for ClientIp {
    type Rejection = axum::extract::rejection::ExtensionRejection;

    async fn from_request_parts(
        parts: &mut Parts,
        server: &Arc<Server>,
    ) -> Result<Self, Self::Rejection> {
        let ConnectInfo(peer) =
            ConnectInfo::<SocketAddr>::from_request_parts(parts, server).await?;
        let peer = peer.ip().to_canonical();
        // The proxy appends the address it sees; everything before may be made up.
        let forwarded = || {
            let header = parts.headers.get_all("x-forwarded-for").iter().next_back()?;
            header.to_str().ok()?.rsplit(',').next()?.trim().parse().ok()
        };
        let trusted = server.trusted_proxy == Some(peer);
        Ok(Self(if trusted { forwarded().unwrap_or(peer) } else { peer }))
    }
}

async fn metrics(State(server): State<Arc<Server>>) -> String {
    let s = server.hub.media().stats();
    let mut out = String::new();
    let mut add = |name: &str, kind: &str, value: String| {
        out.push_str(&format!("# TYPE openspeak_{name} {kind}\nopenspeak_{name} {value}\n"));
    };
    let seconds = |micros: u64| (micros as f64 / 1e6).to_string();
    add("users", "gauge", server.hub.user_count().to_string());
    add("voice_packets_received_total", "counter", s.packets_in.load(Relaxed).to_string());
    add("voice_packets_sent_total", "counter", s.packets_out.load(Relaxed).to_string());
    add("voice_packets_rejected_total", "counter", s.packets_rejected.load(Relaxed).to_string());
    add("voice_packets_no_slot_total", "counter", s.packets_no_slot.load(Relaxed).to_string());
    add("screen_bytes_received_total", "counter", s.screen_bytes_in.load(Relaxed).to_string());
    add("screen_bytes_sent_total", "counter", s.screen_bytes_out.load(Relaxed).to_string());
    add(
        "screen_packets_rejected_total",
        "counter",
        s.screen_packets_rejected.load(Relaxed).to_string(),
    );
    add("voice_forward_seconds_total", "counter", seconds(s.forward_micros_total.load(Relaxed)));
    add("voice_forward_seconds_max", "gauge", seconds(s.forward_micros_max.load(Relaxed)));
    out
}

/// The address this machine uses for outgoing traffic. No packet is sent.
pub async fn detect_ip() -> IpAddr {
    let probe = async {
        let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).await?;
        // TEST-NET-1, reserved for documentation; only the routing table is consulted.
        socket.connect((Ipv4Addr::new(192, 0, 2, 1), 9)).await?;
        socket.local_addr()
    };
    probe.await.map_or(Ipv4Addr::LOCALHOST.into(), |a| a.ip())
}
