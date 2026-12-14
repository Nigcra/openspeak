use std::collections::HashMap;
use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;
use std::time::{Duration, Instant};

use openspeak_protocol::{OPUS_PAYLOAD_TYPE, SessionId, WHISPERED};
use str0m::change::SdpOffer;
use str0m::media::{Direction, MediaKind, Mid};
use str0m::net::{Protocol, Receive};
use str0m::rtp::{RtpPacket, RtpWrite};
use str0m::{Candidate, Event, IceConnectionState, Input, Output, Rtc};
use tokio::net::UdpSocket;
use tokio::sync::mpsc;
use tracing::{debug, info, warn};

use crate::slots::{SlotMap, Stretches};
use crate::{Command, MediaError, MediaEvent, MediaStats, Route};

/// Upper bound on receive streams a client may negotiate.
const MAX_SLOTS: usize = 32;
/// The largest packet Opus can produce for one frame.
const MAX_OPUS_PAYLOAD: usize = 1275;
/// 10 ms frames make 100 packets per second; leave headroom for bursts.
const MAX_PACKETS_PER_SECOND: f64 = 120.0;
const PACKET_BURST: f64 = 60.0;
const CONNECT_TIMEOUT: Duration = Duration::from_secs(20);

pub struct Engine {
    socket: UdpSocket,
    advertised: SocketAddr,
    peers: HashMap<SessionId, Peer>,
    /// Kept apart from `peers`: a route may be set before media connects.
    routes: HashMap<SessionId, Route>,
    events: mpsc::UnboundedSender<MediaEvent>,
    stats: Arc<MediaStats>,
}

struct Peer {
    rtc: Rtc,
    slots: SlotMap,
    slot_mids: Vec<Mid>,
    wake_at: Instant,
    created: Instant,
    connected: bool,
    limiter: RateLimiter,
    stretches: Stretches,
}

struct RateLimiter {
    tokens: f64,
    updated: Instant,
}

impl RateLimiter {
    fn new(now: Instant) -> Self {
        Self { tokens: PACKET_BURST, updated: now }
    }

    fn allow(&mut self, now: Instant) -> bool {
        let refill = now.saturating_duration_since(self.updated).as_secs_f64();
        self.tokens = (self.tokens + refill * MAX_PACKETS_PER_SECOND).min(PACKET_BURST);
        self.updated = now;
        if self.tokens < 1.0 {
            return false;
        }
        self.tokens -= 1.0;
        true
    }
}

impl Engine {
    pub fn new(
        socket: UdpSocket,
        advertised: SocketAddr,
        events: mpsc::UnboundedSender<MediaEvent>,
        stats: Arc<MediaStats>,
    ) -> Self {
        Self { socket, advertised, peers: HashMap::new(), routes: HashMap::new(), events, stats }
    }

    pub async fn run(mut self, mut commands: mpsc::UnboundedReceiver<Command>) {
        let mut buf = vec![0u8; 2048];
        loop {
            let wake_at = self
                .peers
                .values()
                .map(|p| p.wake_at)
                .min()
                .unwrap_or_else(|| Instant::now() + Duration::from_secs(60));

            tokio::select! {
                // Route changes go first so that nobody is heard after leaving.
                biased;
                command = commands.recv() => match command {
                    Some(command) => self.handle_command(command).await,
                    None => return,
                },
                received = self.socket.recv_from(&mut buf) => match received {
                    Ok((len, source)) => self.handle_datagram(&buf[..len], source).await,
                    // Windows reports an ICMP "port unreachable" of an earlier
                    // send here. It says nothing about the socket itself.
                    Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => {}
                    Err(e) => {
                        warn!("reading from the media socket failed: {e}");
                        tokio::time::sleep(Duration::from_millis(10)).await;
                    }
                },
                () = tokio::time::sleep_until(wake_at.into()) => self.handle_timeouts().await,
            }
        }
    }

    async fn handle_command(&mut self, command: Command) {
        match command {
            Command::Connect { session, sdp, reply } => {
                let result = self.connect(session, &sdp);
                let accepted = result.is_ok();
                let _ = reply.send(result);
                if accepted {
                    self.drive(session, Instant::now()).await;
                }
            }
            Command::SetRoute { session, route } => {
                self.routes.insert(session, route);
            }
            Command::Disconnect { session } => {
                self.routes.remove(&session);
                if let Some(mut peer) = self.peers.remove(&session) {
                    // Best effort goodbye; the client also sees the WebSocket close.
                    if peer.rtc.close().is_ok() {
                        let _ = drive_peer(&mut peer, &self.socket, Instant::now()).await;
                    }
                }
            }
        }
    }

    fn connect(&mut self, session: SessionId, sdp: &str) -> Result<String, MediaError> {
        if self.peers.contains_key(&session) {
            return Err(MediaError::AlreadyConnected);
        }
        let invalid = |e: &dyn std::fmt::Display| MediaError::Offer(e.to_string());
        let now = Instant::now();

        let offer = SdpOffer::from_sdp_string(sdp).map_err(|e| invalid(&e))?;
        let mut rtc = Rtc::builder()
            .set_ice_lite(true)
            .set_rtp_mode(true)
            .clear_codecs()
            .enable_opus(true, false)
            .build(now);
        let candidate = Candidate::host(self.advertised, "udp").map_err(|e| invalid(&e))?;
        rtc.add_local_candidate(candidate);
        let answer = rtc.sdp_api().accept_offer(offer).map_err(|e| invalid(&e))?;

        self.peers.insert(
            session,
            Peer {
                rtc,
                slots: SlotMap::default(),
                slot_mids: Vec::new(),
                wake_at: now,
                created: now,
                connected: false,
                limiter: RateLimiter::new(now),
                stretches: Stretches::default(),
            },
        );
        Ok(answer.to_sdp_string())
    }

    async fn handle_datagram(&mut self, data: &[u8], source: SocketAddr) {
        let now = Instant::now();
        // The socket may be bound to a wildcard address, but ICE only knows the
        // advertised one, so that is what datagrams are said to have arrived at.
        let Ok(receive) = Receive::new(Protocol::Udp, source, self.advertised, data) else {
            return;
        };
        let input = Input::Receive(now, receive);
        let Some((&session, peer)) = self.peers.iter_mut().find(|(_, p)| p.rtc.accepts(&input))
        else {
            return;
        };
        if let Err(e) = peer.rtc.handle_input(input) {
            debug!(session, "media input rejected: {e}");
            self.lose(session);
            return;
        }
        self.drive(session, now).await;
    }

    async fn handle_timeouts(&mut self) {
        let now = Instant::now();
        let due: Vec<_> =
            self.peers.iter().filter(|(_, p)| p.wake_at <= now).map(|(id, _)| *id).collect();
        for session in due {
            let Some(peer) = self.peers.get_mut(&session) else { continue };
            let timed_out = !peer.connected && now - peer.created > CONNECT_TIMEOUT;
            if timed_out || peer.rtc.handle_input(Input::Timeout(now)).is_err() {
                self.lose(session);
            } else {
                self.drive(session, now).await;
            }
        }
    }

    /// Lets a session send what it has pending and forwards the voice it received.
    async fn drive(&mut self, session: SessionId, now: Instant) {
        let Some(peer) = self.peers.get_mut(&session) else { return };
        let Ok(voice) = drive_peer(peer, &self.socket, now).await else {
            self.lose(session);
            return;
        };
        for packet in voice {
            self.forward(session, &packet, now).await;
        }
    }

    async fn forward(&mut self, speaker: SessionId, packet: &RtpPacket, received: Instant) {
        self.stats.packets_in.fetch_add(1, Relaxed);
        let Some(peer) = self.peers.get_mut(&speaker) else { return };
        if *packet.header.payload_type != OPUS_PAYLOAD_TYPE
            || packet.payload.is_empty()
            || packet.payload.len() > MAX_OPUS_PAYLOAD
            || !peer.limiter.allow(received)
        {
            self.stats.packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        let header = &packet.header;
        let whisper_id = (header.csrc_count > 0).then(|| header.csrc[0]);
        let Some(stretch) = peer.stretches.enter(whisper_id, *packet.seq_no) else { return };
        let Some(from) = self.routes.get(&speaker) else { return };
        // A whisper that is unknown or not allowed is heard by nobody.
        let whisper = match whisper_id {
            Some(id) => match from.whisper.as_ref().filter(|w| w.id == id) {
                Some(whisper) => Some(whisper),
                None => return,
            },
            None if from.may_speak => None,
            None => return,
        };
        let sources = [speaker, WHISPERED];
        let sources = if whisper.is_some() { &sources[..] } else { &sources[..1] };

        let mut lost = Vec::new();
        for (&listener, peer) in &mut self.peers {
            let hears = listener != speaker
                && peer.connected
                && self.routes.get(&listener).is_some_and(|r| {
                    r.may_hear
                        && match whisper {
                            Some(w) => {
                                w.sessions.contains(&listener) || w.channels.contains(&r.channel)
                            }
                            None => r.channel == from.channel,
                        }
                });
            if !hears {
                continue;
            }
            let Some(out) =
                peer.slots.rewrite(speaker, stretch, *packet.seq_no, header.timestamp, received)
            else {
                self.stats.packets_no_slot.fetch_add(1, Relaxed);
                continue;
            };
            let mut api = peer.rtc.direct_api();
            let Some(stream) = api.stream_tx_by_mid(peer.slot_mids[out.slot], None) else {
                continue;
            };
            stream.write_rtp(
                RtpWrite::new(
                    OPUS_PAYLOAD_TYPE.into(),
                    out.seq.into(),
                    out.timestamp,
                    received,
                    packet.payload.clone(),
                )
                .marker(header.marker || out.restarted)
                .csrc(sources),
            );
            self.stats.packets_out.fetch_add(1, Relaxed);

            // str0m only releases queued packets once told that time has passed.
            let now = Instant::now();
            if peer.rtc.handle_input(Input::Timeout(now)).is_err()
                || drive_listener(peer, &self.socket, now).await.is_err()
            {
                lost.push(listener);
            }
        }
        self.stats.forwarded(received.elapsed().as_micros() as u64);
        for session in lost {
            self.lose(session);
        }
    }

    fn lose(&mut self, session: SessionId) {
        if self.peers.remove(&session).is_some() {
            info!(session, "media connection lost");
            let _ = self.events.send(MediaEvent::Lost(session));
        }
    }
}

struct Lost;

/// While forwarding, voice arriving from the listener is impossible: no datagram
/// of theirs was processed. Anything else is handled as usual.
async fn drive_listener(peer: &mut Peer, socket: &UdpSocket, now: Instant) -> Result<(), Lost> {
    drive_peer(peer, socket, now).await.map(|voice| debug_assert!(voice.is_empty()))
}

/// Polls a session until it is idle, sending its datagrams. Returns received voice.
async fn drive_peer(
    peer: &mut Peer,
    socket: &UdpSocket,
    now: Instant,
) -> Result<Vec<RtpPacket>, Lost> {
    let mut voice = Vec::new();
    loop {
        if !peer.rtc.is_alive() {
            return Err(Lost);
        }
        match peer.rtc.poll_output() {
            Err(e) => {
                debug!("media session failed: {e}");
                return Err(Lost);
            }
            Ok(Output::Timeout(at)) => {
                peer.wake_at = at.max(now + Duration::from_millis(1));
                if !peer.connected {
                    peer.wake_at = peer.wake_at.min(now + CONNECT_TIMEOUT);
                }
                return Ok(voice);
            }
            Ok(Output::Transmit(t)) => {
                // UDP is allowed to fail; ICE notices if the path is really gone.
                if let Err(e) = socket.send_to(&t.contents, t.destination).await {
                    debug!("sending to {} failed: {e}", t.destination);
                }
            }
            Ok(Output::Event(event)) => match event {
                Event::Connected => peer.connected = true,
                Event::IceConnectionStateChange(IceConnectionState::Disconnected) => {
                    return Err(Lost);
                }
                Event::MediaAdded(m)
                    if m.kind == MediaKind::Audio
                        && m.direction == Direction::SendOnly
                        && peer.slot_mids.len() < MAX_SLOTS =>
                {
                    peer.slot_mids.push(m.mid);
                    peer.slots.add_slot();
                }
                Event::RtpPacket(packet) => voice.push(packet),
                _ => {}
            },
        }
    }
}
