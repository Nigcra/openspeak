//! The media plane. The control plane talks to it through [`MediaHandle`]. One task reads the
//! UDP socket and hands each datagram to the shard of its session; there is a shard for each
//! core, up to [`MAX_SHARDS`]. A shard handles what has arrived, then sends what that caused in
//! one go.
//!
//! Audio and video are forwarded without decoding. A packet only ever reaches sessions whose
//! [`Route`] is in the speaker's channel, or those it is whispered to. A session
//! without a route neither sends nor receives.
//!
//! Every packet says itself whether it is whispered. A message could arrive later
//! than the voice, and then the wrong people would hear it.

mod bots;
mod dispatch;
mod engine;
mod outbox;
mod slots;
mod view;

use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering::Relaxed};

use openspeak_protocol::{ChannelId, SessionId};
use tokio::net::UdpSocket;
use tokio::sync::{mpsc, oneshot};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Route {
    pub channel: ChannelId,
    /// In the channel. Whispering is separate.
    pub may_speak: bool,
    pub may_hear: bool,
    /// Whether voice in the channel that is marked with
    /// [`openspeak_protocol::PRIORITY_SPEECH`] goes out with priority. Otherwise it is heard as
    /// usual.
    pub priority: bool,
    pub whisper: Option<Whisper>,
    /// Whether video of the screen is passed on.
    pub sharing: bool,
    /// Whether video of the webcam is passed on.
    pub camera: bool,
    /// Whether the sound of the screen is passed on as well.
    pub screen_sound: bool,
    /// Whose video to receive, if they share it in the same channel, each in a video
    /// section of its own. Webcams are session ids with `CAMERA`.
    pub watching: Vec<SessionId>,
    /// Whether to receive the sound of the screens in `watching`, among the voices.
    pub hear_screens: bool,
    /// What the screen of this session may use in kbit/s, with its sound. 0 for the limit
    /// given to [`MediaHandle::start`].
    pub screen_kbps: u32,
}

/// Who hears packets whose CSRC is `id`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Whisper {
    pub id: u32,
    pub sessions: Vec<SessionId>,
    /// Everyone in them.
    pub channels: Vec<ChannelId>,
}

/// What a client offers for its media connection.
#[derive(Debug, Clone, Default)]
pub struct Offer {
    pub sdp: String,
    /// How many of the audio sections it receives in, the first ones, are for the sound of
    /// screens. The rest are for voices, which then go there alone. At most
    /// [`openspeak_protocol::SCREEN_SOUND_SLOTS`].
    pub screen_sound_slots: usize,
}

#[derive(Debug, thiserror::Error)]
pub enum MediaError {
    #[error("invalid SDP offer: {0}")]
    Offer(String),
    #[error("the session already has a media connection")]
    AlreadyConnected,
    #[error("the media engine is not running")]
    Stopped,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MediaEvent {
    /// The media connection of this session ended or never came up.
    Lost(SessionId),
}

#[derive(Debug, Default)]
pub struct MediaStats {
    pub packets_in: AtomicU64,
    pub packets_out: AtomicU64,
    /// Packets refused because a sender exceeded the rate or size limit.
    pub packets_rejected: AtomicU64,
    /// Packets not delivered to a listener because all its slots were busy.
    pub packets_no_slot: AtomicU64,
    /// Packets of the sound of screens not delivered because all streams for it were busy.
    pub screen_sound_no_slot: AtomicU64,
    pub screen_bytes_in: AtomicU64,
    pub screen_bytes_out: AtomicU64,
    /// Packets of screens, also of their sound, refused because a sender exceeded the limit.
    pub screen_packets_rejected: AtomicU64,
    /// Time from reading a voice packet to having sent every copy of it.
    pub forward_micros_total: AtomicU64,
    pub forward_micros_max: AtomicU64,
    /// How many packets took at most `FORWARD_BUCKETS[i]` microseconds; the last one counts
    /// all. Not cumulative.
    pub forward_buckets: [AtomicU64; FORWARD_BUCKETS.len() + 1],
}

/// Upper bounds of the buckets of forwarding times, in microseconds.
pub const FORWARD_BUCKETS: [u64; 10] =
    [50, 100, 200, 500, 1_000, 2_000, 5_000, 10_000, 20_000, 50_000];

impl MediaStats {
    fn forwarded(&self, micros: u64) {
        self.forward_micros_total.fetch_add(micros, Relaxed);
        self.forward_micros_max.fetch_max(micros, Relaxed);
        let bucket =
            FORWARD_BUCKETS.iter().position(|&b| micros <= b).unwrap_or(FORWARD_BUCKETS.len());
        self.forward_buckets[bucket].fetch_add(1, Relaxed);
    }

    /// Packets forwarded so far, in buckets as for Prometheus: cumulative, the last being all.
    pub fn forward_histogram(&self) -> [u64; FORWARD_BUCKETS.len() + 1] {
        let mut total = 0;
        std::array::from_fn(|i| {
            total += self.forward_buckets[i].load(Relaxed);
            total
        })
    }
}

enum Command {
    Connect { session: SessionId, offer: Offer, reply: oneshot::Sender<Result<String, MediaError>> },
    SetRoute { session: SessionId, route: Route },
    Disconnect { session: SessionId },
    BotSound { session: SessionId, payload: Vec<u8> },
}

/// More shards than this help little: each passes every packet of sound on to all others.
pub const MAX_SHARDS: usize = 8;

/// Ends the server if a part of the engine fails. Everybody in that part would hear nothing any
/// more while all else seems fine; Docker or a service manager starts the server again.
fn watch(part: tokio::task::JoinHandle<()>) {
    tokio::spawn(async move {
        if part.await.is_err_and(|e| e.is_panic()) {
            tracing::error!("a part of the voice engine has failed, ending the server");
            std::process::exit(1);
        }
    });
}

#[derive(Clone)]
pub struct MediaHandle {
    commands: mpsc::UnboundedSender<Command>,
    stats: Arc<MediaStats>,
}

impl MediaHandle {
    /// Starts the engine on the current Tokio runtime. `advertised` is the
    /// address clients are told to send audio to. `max_screen_kbps` limits the video of
    /// every single sender whose route sets no other limit. 0 turns screens off.
    pub fn start(
        socket: UdpSocket,
        advertised: SocketAddr,
        max_screen_kbps: u32,
    ) -> (Self, mpsc::UnboundedReceiver<MediaEvent>) {
        let shards =
            std::thread::available_parallelism().map_or(2, |n| n.get()).clamp(2, MAX_SHARDS);
        Self::start_shards(socket, advertised, max_screen_kbps, shards)
    }

    fn start_shards(
        socket: UdpSocket,
        advertised: SocketAddr,
        max_screen_kbps: u32,
        shards: usize,
    ) -> (Self, mpsc::UnboundedReceiver<MediaEvent>) {
        let (commands, command_rx) = mpsc::unbounded_channel();
        let (event_tx, events) = mpsc::unbounded_channel();
        let stats = Arc::new(MediaStats::default());
        let socket = Arc::new(socket);
        let directory = Arc::new(dispatch::Directory::new(shards));
        let channels: Vec<_> =
            (0..shards).map(|_| (mpsc::unbounded_channel(), mpsc::unbounded_channel())).collect();
        let work: Vec<_> = channels.iter().map(|(_, (work, _))| work.clone()).collect();
        let mut inboxes = Vec::with_capacity(shards);
        for (index, ((command_tx, command_rx), (work_tx, work_rx))) in
            channels.into_iter().enumerate()
        {
            let waiting = Arc::new(AtomicUsize::new(0));
            let shard = engine::Shard::new(engine::ShardSetup {
                index,
                socket: socket.clone(),
                advertised,
                max_screen_kbps,
                directory: directory.clone(),
                shards: engine::Peers { work: work.clone() },
                waiting: waiting.clone(),
                events: event_tx.clone(),
                stats: stats.clone(),
            });
            watch(tokio::spawn(shard.run(command_rx, work_rx)));
            inboxes.push(dispatch::ShardInbox { commands: command_tx, work: work_tx, waiting });
        }
        let dispatcher = dispatch::Dispatcher { socket, directory, shards: inboxes, warned: None };
        watch(tokio::spawn(dispatcher.run(command_rx)));
        (Self { commands, stats }, events)
    }

    /// Answers an SDP offer. Audio does not flow until [`Self::set_route`].
    pub async fn connect(&self, session: SessionId, offer: Offer) -> Result<String, MediaError> {
        let (reply, answer) = oneshot::channel();
        self.commands
            .send(Command::Connect { session, offer, reply })
            .map_err(|_| MediaError::Stopped)?;
        answer.await.map_err(|_| MediaError::Stopped)?
    }

    /// Takes effect before any later call on this handle; may precede `connect`.
    pub fn set_route(&self, session: SessionId, route: Route) {
        let _ = self.commands.send(Command::SetRoute { session, route });
    }

    /// A packet of Opus from a bot, which has no media connection. It is passed on like voice,
    /// at the pace of its length, to whoever its route lets hear it.
    pub fn bot_sound(&self, session: SessionId, payload: Vec<u8>) {
        let _ = self.commands.send(Command::BotSound { session, payload });
    }

    pub fn disconnect(&self, session: SessionId) {
        let _ = self.commands.send(Command::Disconnect { session });
    }

    pub fn stats(&self) -> &MediaStats {
        &self.stats
    }
}
