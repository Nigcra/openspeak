//! End-to-end tests over real sockets: WebSocket signaling, ICE, DTLS and SRTP.

use std::net::{Ipv4Addr, SocketAddr};
use std::time::{Duration, Instant};

use futures_util::{SinkExt, StreamExt};
use openspeak_protocol::{
    ClientMessage, ErrorCode, OPUS_PAYLOAD_TYPE, ServerMessage, SessionId, decode, encode,
};
use openspeak_server::{app, hub::HubConfig};
use str0m::change::SdpAnswer;
use str0m::media::{Direction, MediaKind, Mid};
use str0m::net::{Protocol, Receive};
use str0m::rtp::RtpWrite;
use str0m::{Candidate, Event, Input, Output, Rtc};
use tokio::net::{TcpListener, TcpStream, UdpSocket};
use tokio::time::timeout;
use tokio_tungstenite::{MaybeTlsStream, WebSocketStream, tungstenite::Message};

const WAIT: Duration = Duration::from_secs(10);
const LOBBY: u32 = 1;
const TALK: u32 = 2;

async fn start_server(password: Option<&str>) -> SocketAddr {
    let udp = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let media_addr = udp.local_addr().unwrap();
    let config = HubConfig {
        server_name: "test".into(),
        channels: vec!["Lobby".into(), "Talk".into()],
        password: password.map(Into::into),
        max_users: 8,
    };
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
    let addr = listener.local_addr().unwrap();
    let app = app(config, udp, media_addr);
    tokio::spawn(async move { axum::serve(listener, app).await.unwrap() });
    addr
}

struct Signaling(WebSocketStream<MaybeTlsStream<TcpStream>>);

impl Signaling {
    async fn open(server: SocketAddr) -> Self {
        Self(tokio_tungstenite::connect_async(format!("ws://{server}/ws")).await.unwrap().0)
    }

    async fn send(&mut self, message: &ClientMessage) {
        self.0.send(Message::text(encode(message))).await.unwrap();
    }

    async fn recv(&mut self) -> Option<ServerMessage> {
        loop {
            match timeout(WAIT, self.0.next()).await.expect("server went silent")?.ok()? {
                Message::Text(text) => return Some(decode(&text).unwrap()),
                Message::Close(_) => return None,
                _ => {}
            }
        }
    }

    async fn recv_until<T>(&mut self, mut pick: impl FnMut(ServerMessage) -> Option<T>) -> T {
        loop {
            if let Some(found) = pick(self.recv().await.expect("connection closed")) {
                return found;
            }
        }
    }

    async fn login(&mut self, nickname: &str, password: Option<&str>) -> ServerMessage {
        let password = password.map(Into::into);
        self.send(&ClientMessage::Hello { nickname: nickname.into(), password }).await;
        self.recv().await.unwrap()
    }
}

/// Received voice: who spoke and what.
type Heard = (SessionId, Vec<u8>);

struct Client {
    id: SessionId,
    ws: Signaling,
    rtc: Rtc,
    udp: UdpSocket,
    mic: Mid,
    connected: bool,
    heard: Vec<Heard>,
    next_seq: u64,
}

impl Client {
    async fn connect(server: SocketAddr, nickname: &str) -> Self {
        let mut ws = Signaling::open(server).await;
        let ServerMessage::Welcome { session_id: id, .. } = ws.login(nickname, None).await else {
            panic!("not welcome");
        };

        let udp = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).await.unwrap();
        let mut rtc = Rtc::builder()
            .set_rtp_mode(true)
            .clear_codecs()
            .enable_opus(true, false)
            .build(Instant::now());
        rtc.add_local_candidate(Candidate::host(udp.local_addr().unwrap(), "udp").unwrap());
        let mut sdp = rtc.sdp_api();
        let mic = sdp.add_media(MediaKind::Audio, Direction::SendOnly, None, None, None);
        for _ in 0..2 {
            sdp.add_media(MediaKind::Audio, Direction::RecvOnly, None, None, None);
        }
        let (offer, pending) = sdp.apply().unwrap();

        ws.send(&ClientMessage::MediaOffer { sdp: offer.to_sdp_string() }).await;
        let answer = ws
            .recv_until(|m| match m {
                ServerMessage::MediaAnswer { sdp } => Some(sdp),
                ServerMessage::Error { message, .. } => panic!("{message}"),
                _ => None,
            })
            .await;
        // libdatachannel assigns incoming packets to tracks by these lines.
        assert!(answer.matches("a=ssrc:").count() >= 2, "{answer}");
        rtc.sdp_api().accept_answer(pending, SdpAnswer::from_sdp_string(&answer).unwrap()).unwrap();

        let mut client =
            Self { id, ws, rtc, udp, mic, connected: false, heard: vec![], next_seq: 1000 };
        let deadline = Instant::now() + WAIT;
        while !client.connected {
            assert!(Instant::now() < deadline, "media did not connect");
            client.run_for(Duration::from_millis(10)).await;
        }
        client
    }

    async fn join(&mut self, channel_id: u32) {
        self.ws.send(&ClientMessage::Join { channel_id }).await;
        self.await_own(|m| matches!(m, ServerMessage::UserMoved { .. })).await;
    }

    async fn set_state(&mut self, muted: bool, deafened: bool) {
        self.ws.send(&ClientMessage::SetState { muted, deafened }).await;
        self.await_own(|m| matches!(m, ServerMessage::UserState { .. })).await;
    }

    async fn await_own(&mut self, matches: impl Fn(&ServerMessage) -> bool) {
        let me = self.id;
        self.ws
            .recv_until(|m| {
                let from = match &m {
                    ServerMessage::UserMoved { session_id, .. }
                    | ServerMessage::UserState { session_id, .. } => *session_id,
                    _ => return None,
                };
                (from == me && matches(&m)).then_some(())
            })
            .await;
    }

    fn speak(&mut self, payload: &[u8]) {
        let seq = self.next_seq;
        self.next_seq += 1;
        let mut api = self.rtc.direct_api();
        api.stream_tx_by_mid(self.mic, None).unwrap().write_rtp(RtpWrite::new(
            OPUS_PAYLOAD_TYPE.into(),
            seq.into(),
            (seq * 960) as u32,
            Instant::now(),
            payload,
        ));
        self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap();
    }

    async fn run_for(&mut self, duration: Duration) {
        let until = Instant::now() + duration;
        let mut buf = vec![0; 2048];
        loop {
            let wake = match self.rtc.poll_output().unwrap() {
                Output::Transmit(t) => {
                    self.udp.send_to(&t.contents, t.destination).await.unwrap();
                    continue;
                }
                Output::Event(Event::Connected) => {
                    self.connected = true;
                    continue;
                }
                Output::Event(Event::RtpPacket(p)) => {
                    assert_eq!(p.header.csrc_count, 1);
                    self.heard.push((p.header.csrc[0], p.payload.to_vec()));
                    continue;
                }
                Output::Event(_) => continue,
                Output::Timeout(at) => at,
            };
            let now = Instant::now();
            if now >= until {
                return;
            }
            let local = self.udp.local_addr().unwrap();
            let wait = wake.min(until).saturating_duration_since(now);
            match timeout(wait, self.udp.recv_from(&mut buf)).await {
                Ok(Ok((len, from))) => {
                    let r = Receive::new(Protocol::Udp, from, local, &buf[..len]).unwrap();
                    self.rtc.handle_input(Input::Receive(Instant::now(), r)).unwrap();
                }
                _ => self.rtc.handle_input(Input::Timeout(Instant::now())).unwrap(),
            }
        }
    }
}

/// Lets `speaker` say `payload` and everybody listen, then returns what each heard.
async fn say<const N: usize>(
    speaker: &mut Client,
    payload: &[u8],
    listeners: [&mut Client; N],
) -> [Vec<Heard>; N] {
    speaker.speak(payload);
    speaker.run_for(Duration::from_millis(20)).await;
    let mut result = [const { Vec::new() }; N];
    for (i, l) in listeners.into_iter().enumerate() {
        l.run_for(Duration::from_millis(150)).await;
        result[i] = std::mem::take(&mut l.heard);
    }
    result
}

#[tokio::test]
async fn voice_stays_within_the_channel() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let mut c = Client::connect(server, "c").await;
    c.join(TALK).await;

    let [b_heard, c_heard] = say(&mut a, b"one", [&mut b, &mut c]).await;
    assert_eq!(b_heard, [(a.id, b"one".to_vec())]);
    assert_eq!(c_heard, []);

    a.join(TALK).await;
    let [b_heard, c_heard] = say(&mut a, b"two", [&mut b, &mut c]).await;
    assert_eq!(b_heard, []);
    assert_eq!(c_heard, [(a.id, b"two".to_vec())]);

    a.run_for(Duration::from_millis(50)).await;
    assert!(a.heard.is_empty(), "speakers must not hear themselves");

    a.join(LOBBY).await;
    let [b_heard, c_heard] = say(&mut a, b"three", [&mut b, &mut c]).await;
    assert_eq!((b_heard.len(), c_heard.len()), (1, 0));
}

#[tokio::test]
async fn mute_and_deafen_are_enforced_by_the_server() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;

    a.set_state(true, false).await;
    assert_eq!(say(&mut a, b"muted", [&mut b]).await, [vec![]]);
    a.set_state(false, false).await;
    b.set_state(false, true).await;
    assert_eq!(say(&mut a, b"deaf", [&mut b]).await, [vec![]]);
    b.set_state(false, false).await;
    assert_eq!(say(&mut a, b"hello", [&mut b]).await, [vec![(a.id, b"hello".to_vec())]]);
}

#[tokio::test]
async fn leaving_is_announced() {
    let server = start_server(None).await;
    let mut a = Signaling::open(server).await;
    a.login("a", None).await;
    let b = Client::connect(server, "b").await;
    let b_id = b.id;
    drop(b);
    let left = a
        .recv_until(|m| match m {
            ServerMessage::UserLeft { session_id } => Some(session_id),
            _ => None,
        })
        .await;
    assert_eq!(left, b_id);
}

#[tokio::test]
async fn logins_are_checked() {
    let server = start_server(Some("secret")).await;
    let code = |m| match m {
        ServerMessage::Error { code, .. } => code,
        other => panic!("expected an error, got {other:?}"),
    };

    for password in [None, Some("wrong")] {
        let mut ws = Signaling::open(server).await;
        assert_eq!(code(ws.login("a", password).await), ErrorCode::AuthenticationFailed);
        assert_eq!(ws.recv().await, None, "the connection must be closed");
    }

    let mut ws = Signaling::open(server).await;
    ws.send(&ClientMessage::Join { channel_id: TALK }).await;
    assert_eq!(code(ws.recv().await.unwrap()), ErrorCode::NotAuthenticated);

    let mut first = Signaling::open(server).await;
    assert!(matches!(first.login("Mick", Some("secret")).await, ServerMessage::Welcome { .. }));
    let mut second = Signaling::open(server).await;
    assert_eq!(code(second.login("mick", Some("secret")).await), ErrorCode::NicknameInUse);

    first.send(&ClientMessage::MediaOffer { sdp: "garbage".into() }).await;
    assert_eq!(code(first.recv().await.unwrap()), ErrorCode::MediaFailed);
    first.send(&ClientMessage::Join { channel_id: 99 }).await;
    assert_eq!(code(first.recv().await.unwrap()), ErrorCode::UnknownChannel);
}
