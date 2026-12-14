//! Control plane: accepts WebSocket connections and drives the media plane.

pub mod hub;
mod session;

use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;

use axum::Router;
use axum::extract::{State, WebSocketUpgrade};
use axum::response::Response;
use axum::routing::get;
use openspeak_media::{MediaEvent, MediaHandle};
use tokio::net::UdpSocket;

use crate::hub::{Hub, HubConfig};

/// Large enough for any SDP offer, small enough to be harmless.
const MAX_MESSAGE_BYTES: usize = 64 * 1024;

/// Starts the media plane on `socket` and returns the HTTP application.
pub fn app(config: HubConfig, socket: UdpSocket, advertised: SocketAddr) -> Router {
    let (media, mut events) = MediaHandle::start(socket, advertised);
    let hub = Arc::new(Hub::new(config, media));

    let on_event = hub.clone();
    tokio::spawn(async move {
        while let Some(MediaEvent::Lost(session)) = events.recv().await {
            on_event.remove(session);
        }
    });

    Router::new()
        .route("/healthz", get(|| async { "ok" }))
        .route("/metrics", get(metrics))
        .route("/ws", get(upgrade))
        .with_state(hub)
}

async fn upgrade(ws: WebSocketUpgrade, State(hub): State<Arc<Hub>>) -> Response {
    ws.max_message_size(MAX_MESSAGE_BYTES)
        .max_frame_size(MAX_MESSAGE_BYTES)
        .on_upgrade(move |socket| session::run(socket, hub))
}

async fn metrics(State(hub): State<Arc<Hub>>) -> String {
    let s = hub.media().stats();
    let mut out = String::new();
    let mut add = |name: &str, kind: &str, value: String| {
        out.push_str(&format!("# TYPE openspeak_{name} {kind}\nopenspeak_{name} {value}\n"));
    };
    let seconds = |micros: u64| (micros as f64 / 1e6).to_string();
    add("users", "gauge", hub.user_count().to_string());
    add("voice_packets_received_total", "counter", s.packets_in.load(Relaxed).to_string());
    add("voice_packets_sent_total", "counter", s.packets_out.load(Relaxed).to_string());
    add("voice_packets_rejected_total", "counter", s.packets_rejected.load(Relaxed).to_string());
    add("voice_packets_no_slot_total", "counter", s.packets_no_slot.load(Relaxed).to_string());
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
