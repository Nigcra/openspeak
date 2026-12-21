use std::collections::HashMap;
use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::Ordering::Relaxed;
use std::time::{Duration, Instant};

use openspeak_protocol::{
    CAMERA, H264_PAYLOAD_TYPE, MAX_VIEWS, OPUS_PAYLOAD_TYPE, SCREEN_SOUND, SessionId,
    VP9_PAYLOAD_TYPE, WHISPERED,
};
use str0m::change::SdpOffer;
use str0m::media::{Direction, KeyframeRequestKind, MediaKind, Mid};
use str0m::net::{Protocol, Receive};
use str0m::rtp::{RtpPacket, RtpWrite};
use str0m::{Candidate, Event, IceConnectionState, Input, Output, Rtc};
use tokio::net::UdpSocket;
use tokio::sync::mpsc;
use tracing::{debug, info, warn};

use crate::bots::BotSound;
use crate::outbox::Outbox;
use crate::slots::{SlotMap, SourceId, Stretches, screen_sound_of, voice_of};
use crate::view::{View, starts_keyframe};
use crate::{Command, MediaError, MediaEvent, MediaStats, Route};

/// Upper bound on receive streams a client may negotiate.
const MAX_SLOTS: usize = 32;
/// The largest packet Opus can produce for one frame.
const MAX_OPUS_PAYLOAD: usize = 1275;
/// 10 ms frames make 100 packets per second; leave headroom for bursts.
const MAX_PACKETS_PER_SECOND: f64 = 120.0;
const PACKET_BURST: f64 = 60.0;
/// Clients keep packets small enough for every network.
const MAX_VIDEO_PAYLOAD: usize = 1300;
/// What UDP, SRTP and the like add to a packet, roughly.
const PACKET_OVERHEAD: usize = 50;
/// Keyframes are expensive, and one is enough for all who need it.
const KEYFRAME_INTERVAL: Duration = Duration::from_secs(1);
const CONNECT_TIMEOUT: Duration = Duration::from_secs(20);
/// Webcams need less than screens; this is their limit unless the screen's is lower.
const MAX_CAMERA_KBPS: u32 = 2500;

pub struct Engine {
    socket: UdpSocket,
    advertised: SocketAddr,
    max_screen_kbps: u32,
    peers: HashMap<SessionId, Peer>,
    /// Kept apart from `peers`: a route may be set before media connects.
    routes: HashMap<SessionId, Route>,
    /// Bots that send sound over their WebSocket instead of WebRTC.
    bots: HashMap<SessionId, BotSound>,
    events: mpsc::UnboundedSender<MediaEvent>,
    stats: Arc<MediaStats>,
    /// What is to be sent at the end of this turn of the loop.
    outbox: Outbox,
    /// Sessions that were given packets in this turn; they are driven once at its end.
    dirty: Vec<SessionId>,
    /// Who sent from where, so that a datagram need not be offered to every session.
    by_address: HashMap<SocketAddr, SessionId>,
    /// When the voice packets passed on in this turn arrived.
    forwarded: Vec<Instant>,
}

/// Datagrams handled in one turn of the loop before what they caused is sent.
const DATAGRAMS_PER_TURN: usize = 64;

struct Peer {
    rtc: Rtc,
    /// Listed in [`Engine::dirty`].
    dirty: bool,
    slots: SlotMap,
    slot_mids: Vec<Mid>,
    wake_at: Instant,
    created: Instant,
    connected: bool,
    limiter: RateLimiter,
    stretches: Stretches,
    /// Where the screen of this client arrives.
    screen_mid: Option<Mid>,
    screen_limiter: RateLimiter,
    keyframe_requested: Option<Instant>,
    /// Where the webcam of this client arrives.
    camera_mid: Option<Mid>,
    camera_limiter: RateLimiter,
    camera_keyframe_requested: Option<Instant>,
    /// Where this client receives the screens of others, one in each.
    views: Vec<ViewSlot>,
    /// Where the voice of this client arrives, and the sound of its screen.
    mic_mid: Option<Mid>,
    sound_mid: Option<Mid>,
    sound_limiter: RateLimiter,
    sound_stretches: Stretches,
}

impl Peer {
    /// Whether this packet is a picture of the webcam rather than of the screen.
    fn is_camera(&mut self, packet: &RtpPacket) -> bool {
        let Some(camera) = self.camera_mid else { return false };
        let mut api = self.rtc.direct_api();
        api.stream_rx(&packet.header.ssrc).is_some_and(|s| s.mid() == camera)
    }

    /// Whether this packet is the sound of the screen rather than voice.
    fn is_screen_sound(&mut self, packet: &RtpPacket) -> bool {
        let Some(sound) = self.sound_mid else { return false };
        let mut api = self.rtc.direct_api();
        api.stream_rx(&packet.header.ssrc).is_some_and(|s| s.mid() == sound)
    }
}

struct ViewSlot {
    mid: Mid,
    view: View,
    /// Whose screen goes here. Kept while it is watched, so that the client can leave its
    /// window where it is.
    sharer: Option<SessionId>,
}

impl Peer {
    /// The view that `sharer` goes to, chosen now if it has none: one that is free, or that
    /// holds a screen not watched any more.
    fn view_for(&mut self, sharer: SessionId, watching: &[SessionId]) -> Option<&mut View> {
        let index = match self.views.iter().position(|v| v.sharer == Some(sharer)) {
            Some(index) => index,
            None => {
                let free = self
                    .views
                    .iter()
                    .position(|v| v.sharer.is_none_or(|s| !watching.contains(&s)))?;
                let slot = &mut self.views[free];
                slot.sharer = Some(sharer);
                slot.view.restart();
                free
            }
        };
        Some(&mut self.views[index].view)
    }

    /// Lets views go whose screen is not watched any more.
    fn forget_views(&mut self, watching: &[SessionId]) {
        for slot in &mut self.views {
            if slot.sharer.is_some_and(|s| !watching.contains(&s)) {
                slot.sharer = None;
                slot.view.restart();
            }
        }
    }
}

struct RateLimiter {
    per_second: f64,
    burst: f64,
    tokens: f64,
    updated: Instant,
}

impl RateLimiter {
    fn new(per_second: f64, burst: f64, now: Instant) -> Self {
        Self { per_second, burst, tokens: burst, updated: now }
    }

    /// For packets of voice.
    fn packets(now: Instant) -> Self {
        Self::new(MAX_PACKETS_PER_SECOND, PACKET_BURST, now)
    }

    /// For bytes of video. Encoders do not hit their target exactly, and lost packets are
    /// sent again, so there is some room above the limit.
    fn video(kbps: u32, now: Instant) -> Self {
        let per_second = f64::from(kbps) * 1000.0 / 8.0 * 1.5;
        Self::new(per_second, per_second * 2.0, now)
    }

    fn allow(&mut self, cost: f64, now: Instant) -> bool {
        let refill = now.saturating_duration_since(self.updated).as_secs_f64();
        self.tokens = (self.tokens + refill * self.per_second).min(self.burst);
        self.updated = now;
        if self.tokens < cost {
            return false;
        }
        self.tokens -= cost;
        true
    }
}

impl Engine {
    pub fn new(
        socket: UdpSocket,
        advertised: SocketAddr,
        max_screen_kbps: u32,
        events: mpsc::UnboundedSender<MediaEvent>,
        stats: Arc<MediaStats>,
    ) -> Self {
        Self {
            socket,
            advertised,
            max_screen_kbps,
            peers: HashMap::new(),
            routes: HashMap::new(),
            bots: HashMap::new(),
            events,
            stats,
            outbox: Outbox::default(),
            dirty: Vec::new(),
            by_address: HashMap::new(),
            forwarded: Vec::new(),
        }
    }

    pub async fn run(mut self, mut commands: mpsc::UnboundedReceiver<Command>) {
        let mut buf = vec![0u8; 2048];
        loop {
            let wake_at = self
                .peers
                .values()
                .map(|p| p.wake_at)
                .chain(self.bots.values().filter_map(BotSound::due))
                .min()
                .unwrap_or_else(|| Instant::now() + Duration::from_secs(60));

            tokio::select! {
                // Route changes go first so that nobody is heard after leaving.
                biased;
                command = commands.recv() => match command {
                    Some(command) => self.handle_command(command),
                    None => return,
                },
                received = self.socket.recv_from(&mut buf) => match received {
                    Ok((len, source)) => {
                        self.handle_datagram(&buf[..len], source);
                        // Whatever else has arrived, so that each listener is driven and the
                        // datagrams are sent once for all of it.
                        for _ in 1..DATAGRAMS_PER_TURN {
                            match self.socket.try_recv_from(&mut buf) {
                                Ok((len, source)) => self.handle_datagram(&buf[..len], source),
                                Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => {}
                                Err(_) => break,
                            }
                        }
                    }
                    // Windows reports an ICMP "port unreachable" of an earlier
                    // send here. It says nothing about the socket itself.
                    Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => {}
                    Err(e) => {
                        warn!("reading from the media socket failed: {e}");
                        tokio::time::sleep(Duration::from_millis(10)).await;
                    }
                },
                () = tokio::time::sleep_until(wake_at.into()) => self.handle_timeouts(),
            }
            self.drive_dirty();
            self.outbox.send(&self.socket).await;
            for received in self.forwarded.drain(..) {
                self.stats.forwarded(received.elapsed().as_micros() as u64);
            }
        }
    }

    /// Lets every session that was given packets in this turn put them out.
    fn drive_dirty(&mut self) {
        let now = Instant::now();
        let mut lost = Vec::new();
        for session in std::mem::take(&mut self.dirty) {
            let Some(peer) = self.peers.get_mut(&session) else { continue };
            peer.dirty = false;
            // str0m only releases queued packets once told that time has passed.
            if peer.rtc.handle_input(Input::Timeout(now)).is_err()
                || drive_listener(peer, &mut self.outbox, now).is_err()
            {
                lost.push(session);
            }
        }
        for session in lost {
            self.lose(session);
        }
    }

    fn handle_command(&mut self, command: Command) {
        match command {
            Command::Connect { session, sdp, reply } => {
                let result = self.connect(session, &sdp);
                let accepted = result.is_ok();
                let _ = reply.send(result);
                if accepted {
                    self.drive(session, Instant::now());
                }
            }
            Command::SetRoute { session, route } => {
                let watching = route.watching.clone();
                let limit = self.screen_kbps_of(&route);
                let before = self.routes.insert(session, route);
                let old_limit = before.as_ref().map(|r| self.screen_kbps_of(r));
                let before = before.map(|r| r.watching).unwrap_or_default();
                if old_limit != Some(limit)
                    && let Some(peer) = self.peers.get_mut(&session)
                {
                    peer.screen_limiter = RateLimiter::video(limit, Instant::now());
                    peer.camera_limiter = RateLimiter::video(camera_kbps(limit), Instant::now());
                }
                if watching != before {
                    if let Some(peer) = self.peers.get_mut(&session) {
                        peer.forget_views(&watching);
                    }
                    // Each new one has to begin with a keyframe.
                    for sharer in watching.iter().filter(|s| !before.contains(s)) {
                        self.request_keyframe(*sharer, Instant::now());
                    }
                }
            }
            Command::BotSound { session, payload } => {
                self.stats.packets_in.fetch_add(1, Relaxed);
                let now = Instant::now();
                if !self.bots.entry(session).or_default().push(payload, now) {
                    self.stats.packets_rejected.fetch_add(1, Relaxed);
                }
                self.play_bots(now);
            }
            Command::Disconnect { session } => {
                self.by_address.retain(|_, s| *s != session);
                self.routes.remove(&session);
                self.bots.remove(&session);
                if let Some(mut peer) = self.peers.remove(&session) {
                    // Best effort goodbye; the client also sees the WebSocket close.
                    if peer.rtc.close().is_ok() {
                        let _ = drive_peer(&mut peer, &mut self.outbox, Instant::now());
                    }
                }
            }
        }
    }

    /// What the screen of the session with this route may use.
    fn screen_kbps_of(&self, route: &Route) -> u32 {
        if route.screen_kbps > 0 { route.screen_kbps } else { self.max_screen_kbps }
    }

    fn connect(&mut self, session: SessionId, sdp: &str) -> Result<String, MediaError> {
        if self.peers.contains_key(&session) {
            return Err(MediaError::AlreadyConnected);
        }
        let invalid = |e: &dyn std::fmt::Display| MediaError::Offer(e.to_string());
        let now = Instant::now();

        let offer = SdpOffer::from_sdp_string(sdp).map_err(|e| invalid(&e))?;
        let screens = self.max_screen_kbps > 0;
        let mut config = Rtc::builder()
            .set_ice_lite(true)
            .set_rtp_mode(true)
            .clear_codecs()
            .enable_opus(true, false)
            .enable_vp9(screens);
        if screens {
            // High profile up to level 5.1, enough for 1440p at 60 frames per second. Clients
            // offer exactly this.
            let repair = H264_REPAIR_PAYLOAD_TYPE.into();
            config.codec_config().add_h264(H264_PAYLOAD_TYPE.into(), Some(repair), true, 0x64_0033);
        }
        let mut rtc = config.build(now);
        let candidate = Candidate::host(self.advertised, "udp").map_err(|e| invalid(&e))?;
        rtc.add_local_candidate(candidate);
        let answer = rtc.sdp_api().accept_offer(offer).map_err(|e| invalid(&e))?;

        let limit =
            self.routes.get(&session).map_or(self.max_screen_kbps, |r| self.screen_kbps_of(r));
        self.peers.insert(
            session,
            Peer {
                rtc,
                dirty: false,
                slots: SlotMap::default(),
                slot_mids: Vec::new(),
                wake_at: now,
                created: now,
                connected: false,
                limiter: RateLimiter::packets(now),
                stretches: Stretches::default(),
                screen_mid: None,
                screen_limiter: RateLimiter::video(limit, now),
                keyframe_requested: None,
                camera_mid: None,
                camera_limiter: RateLimiter::video(camera_kbps(limit), now),
                camera_keyframe_requested: None,
                views: Vec::new(),
                mic_mid: None,
                sound_mid: None,
                sound_limiter: RateLimiter::packets(now),
                sound_stretches: Stretches::default(),
            },
        );
        Ok(answer.to_sdp_string())
    }

    fn handle_datagram(&mut self, data: &[u8], source: SocketAddr) {
        let now = Instant::now();
        // The socket may be bound to a wildcard address, but ICE only knows the
        // advertised one, so that is what datagrams are said to have arrived at.
        let Ok(receive) = Receive::new(Protocol::Udp, source, self.advertised, data) else {
            return;
        };
        let input = Input::Receive(now, receive);
        let known = self.by_address.get(&source).copied();
        let session = match known
            .filter(|s| self.peers.get(s).is_some_and(|p| p.rtc.accepts(&input)))
        {
            Some(session) => session,
            None => {
                let Some((&session, _)) = self.peers.iter().find(|(_, p)| p.rtc.accepts(&input))
                else {
                    return;
                };
                self.by_address.insert(source, session);
                session
            }
        };
        let Some(peer) = self.peers.get_mut(&session) else { return };
        if let Err(e) = peer.rtc.handle_input(input) {
            debug!(session, "media input rejected: {e}");
            self.lose(session);
            return;
        }
        self.drive(session, now);
    }

    fn handle_timeouts(&mut self) {
        let now = Instant::now();
        self.play_bots(now);
        let due: Vec<_> =
            self.peers.iter().filter(|(_, p)| p.wake_at <= now).map(|(id, _)| *id).collect();
        for session in due {
            let Some(peer) = self.peers.get_mut(&session) else { continue };
            let timed_out = !peer.connected && now - peer.created > CONNECT_TIMEOUT;
            if timed_out || peer.rtc.handle_input(Input::Timeout(now)).is_err() {
                self.lose(session);
            } else {
                self.drive(session, now);
            }
        }
    }

    /// Lets a session send what it has pending and forwards the voice it received.
    fn drive(&mut self, session: SessionId, now: Instant) {
        let Some(peer) = self.peers.get_mut(&session) else { return };
        let Ok(voice) = drive_peer(peer, &mut self.outbox, now) else {
            self.lose(session);
            return;
        };
        let packets: Vec<_> =
            voice.into_iter().map(|p| (peer.is_screen_sound(&p), peer.is_camera(&p), p)).collect();
        for (screen_sound, camera, packet) in packets {
            if is_video(*packet.header.payload_type) {
                let source = if camera { session | CAMERA } else { session };
                self.forward_video(source, &packet, now);
            } else if screen_sound {
                self.forward_screen_sound(session, &packet, now);
            } else {
                self.forward(session, &packet, now);
            }
        }
    }

    fn forward(&mut self, speaker: SessionId, packet: &RtpPacket, received: Instant) {
        self.stats.packets_in.fetch_add(1, Relaxed);
        let Some(peer) = self.peers.get_mut(&speaker) else { return };
        if *packet.header.payload_type != OPUS_PAYLOAD_TYPE
            || packet.payload.is_empty()
            || packet.payload.len() > MAX_OPUS_PAYLOAD
            || !peer.limiter.allow(1.0, received)
        {
            self.stats.packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        let header = &packet.header;
        let whisper_id = (header.csrc_count > 0).then(|| header.csrc[0]);
        let Some(stretch) = peer.stretches.enter(whisper_id, *packet.seq_no) else { return };
        let voice = Voice {
            whisper_id,
            stretch,
            seq: *packet.seq_no,
            timestamp: header.timestamp,
            marker: header.marker,
            payload: &packet.payload,
        };
        self.deliver(speaker, voice, received);
    }

    /// Sends what bots have queued and is due.
    fn play_bots(&mut self, now: Instant) {
        let due: Vec<_> = self
            .bots
            .iter()
            .filter(|(_, b)| b.due().is_some_and(|at| at <= now))
            .map(|(id, _)| *id)
            .collect();
        for bot in due {
            while let Some(packet) = self.bots.get_mut(&bot).and_then(|b| b.next(now)) {
                let voice = Voice {
                    whisper_id: None,
                    stretch: packet.stretch,
                    seq: packet.seq,
                    timestamp: packet.timestamp,
                    marker: false,
                    payload: &packet.payload,
                };
                self.deliver(bot, voice, now);
            }
        }
    }

    /// Passes voice on to everybody who may hear it.
    fn deliver(&mut self, speaker: SessionId, voice: Voice<'_>, received: Instant) {
        let Voice { whisper_id, stretch, seq, timestamp, marker, payload } = voice;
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
        let listeners: Vec<_> = self
            .routes
            .iter()
            .filter(|&(&listener, r)| {
                listener != speaker
                    && r.may_hear
                    && match whisper {
                        Some(w) => {
                            w.sessions.contains(&listener) || w.channels.contains(&r.channel)
                        }
                        None => r.channel == from.channel,
                    }
            })
            .map(|(&listener, _)| listener)
            .collect();
        let voice = Voice { whisper_id, stretch, seq, timestamp, marker, payload };
        self.send_audio(&listeners, voice_of(speaker), &voice, sources, received);
        // Counted once its copies have been sent, at the end of the turn.
        self.forwarded.push(received);
    }

    /// The sound of a shared screen, for those who watch it and want to hear it.
    fn forward_screen_sound(&mut self, sharer: SessionId, packet: &RtpPacket, received: Instant) {
        let size = packet.payload.len();
        self.stats.screen_bytes_in.fetch_add(size as u64, Relaxed);
        let Some(peer) = self.peers.get_mut(&sharer) else { return };
        if *packet.header.payload_type != OPUS_PAYLOAD_TYPE
            || size == 0
            || size > MAX_OPUS_PAYLOAD
            || !peer.sound_limiter.allow(1.0, received)
            || !peer.screen_limiter.allow((size + PACKET_OVERHEAD) as f64, received)
        {
            self.stats.screen_packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        if !self.routes.get(&sharer).is_some_and(|r| r.screen_sound) {
            return;
        }
        let Some(stretch) = peer.sound_stretches.enter(None, *packet.seq_no) else { return };
        let listeners: Vec<_> = self
            .routes
            .iter()
            .filter(|&(&l, r)| l != sharer && r.hear_screens && r.watching.contains(&sharer))
            .map(|(&l, _)| l)
            .collect();
        let voice = Voice {
            whisper_id: None,
            stretch,
            seq: *packet.seq_no,
            timestamp: packet.header.timestamp,
            marker: packet.header.marker,
            payload: &packet.payload,
        };
        let sent = self.send_audio(
            &listeners,
            screen_sound_of(sharer),
            &voice,
            &[sharer, SCREEN_SOUND],
            received,
        );
        self.stats.screen_bytes_out.fetch_add((size * sent) as u64, Relaxed);
    }

    /// Sends a packet of sound to each of `listeners` that is connected, in a slot of
    /// their own for `source`. Returns to how many.
    fn send_audio(
        &mut self,
        listeners: &[SessionId],
        source: SourceId,
        voice: &Voice<'_>,
        sources: &[u32],
        received: Instant,
    ) -> usize {
        let Voice { stretch, seq, timestamp, marker, payload, .. } = *voice;
        let mut sent = 0;
        for listener in listeners {
            let Some(peer) = self.peers.get_mut(listener) else { continue };
            if !peer.connected {
                continue;
            }
            let Some(out) = peer.slots.rewrite(source, stretch, seq, timestamp, received) else {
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
                    payload.to_vec(),
                )
                .marker(marker || out.restarted)
                .csrc(sources),
            );
            self.stats.packets_out.fetch_add(1, Relaxed);
            sent += 1;
            if !peer.dirty {
                peer.dirty = true;
                self.dirty.push(*listener);
            }
        }
        sent
    }

    /// `sharer` is the session, or with [`CAMERA`] its webcam.
    fn forward_video(&mut self, sharer: SessionId, packet: &RtpPacket, received: Instant) {
        let size = packet.payload.len();
        self.stats.screen_bytes_in.fetch_add(size as u64, Relaxed);
        let (owner, camera) = (sharer & !CAMERA, sharer & CAMERA != 0);
        let Some(peer) = self.peers.get_mut(&owner) else { return };
        let limiter = if camera { &mut peer.camera_limiter } else { &mut peer.screen_limiter };
        if size == 0
            || size > MAX_VIDEO_PAYLOAD
            || !limiter.allow((size + PACKET_OVERHEAD) as f64, received)
        {
            self.stats.screen_packets_rejected.fetch_add(1, Relaxed);
            return;
        }
        let shown = |r: &&Route| if camera { r.camera } else { r.sharing };
        let Some(from) = self.routes.get(&owner).filter(shown) else { return };

        let payload_type = *packet.header.payload_type;
        let keyframe_start = starts_keyframe(payload_type, &packet.payload);
        let mut waiting = false;
        for (&viewer, peer) in &mut self.peers {
            let Some(route) = self.routes.get(&viewer).filter(|r| {
                viewer != owner && r.watching.contains(&sharer) && r.channel == from.channel
            }) else {
                continue;
            };
            if !peer.connected {
                continue;
            }
            let Some(view) = peer.view_for(sharer, &route.watching) else { continue };
            let seq = view.rewrite(sharer, *packet.seq_no, keyframe_start);
            waiting |= view.waiting();
            let Some(seq) = seq else { continue };
            let Some(mid) = peer.views.iter().find(|v| v.sharer == Some(sharer)).map(|v| v.mid)
            else {
                continue;
            };
            let mut api = peer.rtc.direct_api();
            let Some(stream) = api.stream_tx_by_mid(mid, None) else { continue };
            stream.write_rtp(
                RtpWrite::new(
                    payload_type.into(),
                    seq.into(),
                    packet.header.timestamp,
                    received,
                    packet.payload.clone(),
                )
                .marker(packet.header.marker)
                .nackable(true)
                .csrc(&[sharer]),
            );
            self.stats.screen_bytes_out.fetch_add(size as u64, Relaxed);
            if !peer.dirty {
                peer.dirty = true;
                self.dirty.push(viewer);
            }
        }
        if waiting {
            self.request_keyframe(sharer, received);
        }
    }

    /// Does nothing if one was requested recently. Whoever still needs one asks again with
    /// the next packet.
    fn request_keyframe(&mut self, sharer: SessionId, now: Instant) {
        let (owner, camera) = (sharer & !CAMERA, sharer & CAMERA != 0);
        let Some(peer) = self.peers.get_mut(&owner) else { return };
        let Some(mid) = (if camera { peer.camera_mid } else { peer.screen_mid }) else { return };
        let recently = |at| now.saturating_duration_since(at) < KEYFRAME_INTERVAL;
        let requested =
            if camera { &mut peer.camera_keyframe_requested } else { &mut peer.keyframe_requested };
        if requested.is_some_and(recently) {
            return;
        }
        *requested = Some(now);
        let mut api = peer.rtc.direct_api();
        // Missing until the first packet has arrived, and that will be a keyframe.
        let Some(stream) = api.stream_rx_by_mid(mid, None) else { return };
        stream.request_keyframe(KeyframeRequestKind::Pli);
        let failed = peer.rtc.handle_input(Input::Timeout(now)).is_err()
            || drive_listener(peer, &mut self.outbox, now).is_err();
        if failed {
            self.lose(owner);
        }
    }

    fn lose(&mut self, session: SessionId) {
        self.by_address.retain(|_, s| *s != session);
        if self.peers.remove(&session).is_some() {
            info!(session, "media connection lost");
            let _ = self.events.send(MediaEvent::Lost(session));
        }
    }
}

/// Payload type of retransmitted H.264 packets (RFC 4588).
const H264_REPAIR_PAYLOAD_TYPE: u8 = 103;

fn camera_kbps(screen_kbps: u32) -> u32 {
    screen_kbps.min(MAX_CAMERA_KBPS)
}

fn is_video(payload_type: u8) -> bool {
    payload_type == VP9_PAYLOAD_TYPE || payload_type == H264_PAYLOAD_TYPE
}

/// A packet of voice, from a client or a bot.
#[derive(Clone, Copy)]
struct Voice<'a> {
    whisper_id: Option<u32>,
    stretch: u64,
    seq: u64,
    timestamp: u32,
    marker: bool,
    payload: &'a [u8],
}

struct Lost;

/// While forwarding, voice arriving from the listener is impossible: no datagram
/// of theirs was processed. Anything else is handled as usual.
fn drive_listener(peer: &mut Peer, outbox: &mut Outbox, now: Instant) -> Result<(), Lost> {
    drive_peer(peer, outbox, now).map(|voice| debug_assert!(voice.is_empty()))
}

/// Polls a session until it is idle, putting its datagrams into `outbox`. Returns received
/// packets.
fn drive_peer(peer: &mut Peer, outbox: &mut Outbox, now: Instant) -> Result<Vec<RtpPacket>, Lost> {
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
            Ok(Output::Transmit(t)) => outbox.push(t.destination, t.contents.into()),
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
                // The first that the client sends is its voice, a second the sound of its
                // screen.
                Event::MediaAdded(m)
                    if m.kind == MediaKind::Audio && m.direction == Direction::RecvOnly =>
                {
                    if peer.mic_mid.is_none() {
                        peer.mic_mid = Some(m.mid);
                    } else if peer.sound_mid.is_none() {
                        peer.sound_mid = Some(m.mid);
                    }
                }
                // The first video the client sends is its screen, a second its webcam.
                Event::MediaAdded(m) if m.kind == MediaKind::Video => match m.direction {
                    Direction::RecvOnly if peer.camera_mid.is_none() => {
                        if peer.screen_mid.is_none() {
                            peer.screen_mid = Some(m.mid);
                        } else {
                            peer.camera_mid = Some(m.mid);
                        }
                        // Off by default unless the offer announces a separate stream for
                        // repairs. Clients may just send the same packet again.
                        if let Some(s) = peer.rtc.direct_api().stream_rx_by_mid(m.mid, None) {
                            s.suppress_nack(false);
                        }
                    }
                    Direction::SendOnly if peer.views.len() < MAX_VIEWS => {
                        peer.views.push(ViewSlot {
                            mid: m.mid,
                            view: View::default(),
                            sharer: None,
                        });
                    }
                    _ => {}
                },
                Event::KeyframeRequest(r) => {
                    if let Some(slot) = peer.views.iter_mut().find(|v| v.mid == r.mid) {
                        slot.view.want_keyframe();
                    }
                }
                Event::RtpPacket(packet) => voice.push(packet),
                _ => {}
            },
        }
    }
}
