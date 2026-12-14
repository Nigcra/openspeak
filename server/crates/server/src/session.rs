//! One client connection, from the WebSocket handshake to the goodbye.

use std::sync::Arc;
use std::time::Duration;

use axum::extract::ws::{Message, WebSocket};
use futures_util::stream::{SplitSink, SplitStream};
use futures_util::{SinkExt, StreamExt};
use openspeak_protocol::{
    ClientMessage, DecodeError, ErrorCode, ServerMessage, SessionId, decode, encode,
};
use tokio::sync::mpsc;
use tokio::time::{Instant, timeout};
use tracing::{info, warn};

use crate::hub::{Hub, OUTBOX_CAPACITY};

const HELLO_TIMEOUT: Duration = Duration::from_secs(10);
const PING_INTERVAL: Duration = Duration::from_secs(15);
/// No traffic at all, not even pongs, for this long means the client is gone.
const IDLE_TIMEOUT: Duration = Duration::from_secs(40);
const SEND_TIMEOUT: Duration = Duration::from_secs(10);

pub async fn run(socket: WebSocket, hub: Arc<Hub>) {
    let (sink, mut stream) = socket.split();
    let (outbox, outgoing) = mpsc::channel(OUTBOX_CAPACITY);
    let mut writer = tokio::spawn(write(sink, outgoing));

    match timeout(HELLO_TIMEOUT, login(&mut stream, &hub, &outbox)).await {
        Ok(Some(id)) => {
            info!(session = id, "connected");
            // From here on only the hub keeps the connection open: when it drops
            // the session, the writer finishes and the connection ends.
            let replies = outbox.downgrade();
            drop(outbox);
            tokio::select! {
                () = read(&mut stream, &hub, id, &replies) => {}
                _ = &mut writer => {}
            }
            hub.remove(id);
            info!(session = id, "disconnected");
        }
        // Let the writer deliver the reason for the refusal.
        Ok(None) | Err(_) => drop(outbox),
    }
    if !writer.is_finished() && timeout(SEND_TIMEOUT, &mut writer).await.is_err() {
        writer.abort();
    }
}

async fn login(
    stream: &mut SplitStream<WebSocket>,
    hub: &Hub,
    outbox: &mpsc::Sender<ServerMessage>,
) -> Option<SessionId> {
    let error = match decode(&next_text(stream).await?) {
        Ok(ClientMessage::Hello { nickname, password }) => {
            match hub.login(&nickname, password.as_deref(), outbox.clone()) {
                Ok(id) => return Some(id),
                Err(refusal) => error(refusal.code, refusal.message),
            }
        }
        Ok(_) => error(ErrorCode::NotAuthenticated, "the first message must be hello"),
        Err(e) => decode_error(&e),
    };
    let _ = outbox.try_send(error);
    None
}

async fn read(
    stream: &mut SplitStream<WebSocket>,
    hub: &Arc<Hub>,
    id: SessionId,
    replies: &mpsc::WeakSender<ServerMessage>,
) {
    while let Some(text) = next_text(stream).await {
        let reply = match decode(&text) {
            Ok(ClientMessage::Hello { .. }) => {
                Some(error(ErrorCode::BadMessage, "already logged in"))
            }
            Ok(ClientMessage::Join { channel_id }) => {
                hub.join(id, channel_id).err().map(|r| error(r.code, r.message))
            }
            Ok(ClientMessage::SetState { muted, deafened }) => {
                hub.set_state(id, muted, deafened);
                None
            }
            Ok(ClientMessage::MediaOffer { sdp }) => {
                Some(match hub.media().connect(id, sdp).await {
                    Ok(sdp) => ServerMessage::MediaAnswer { sdp },
                    Err(e) => {
                        warn!(session = id, "media setup failed: {e}");
                        error(ErrorCode::MediaFailed, &e.to_string())
                    }
                })
            }
            Err(e) => Some(decode_error(&e)),
        };
        if let Some(reply) = reply {
            let Some(outbox) = replies.upgrade() else { return };
            if outbox.try_send(reply).is_err() {
                return;
            }
        }
    }
}

/// `None` once the connection is closed, broken or idle for too long.
async fn next_text(stream: &mut SplitStream<WebSocket>) -> Option<String> {
    loop {
        match timeout(IDLE_TIMEOUT, stream.next()).await.ok()??.ok()? {
            Message::Text(text) => return Some(text.to_string()),
            Message::Close(_) => return None,
            Message::Binary(_) | Message::Ping(_) | Message::Pong(_) => {}
        }
    }
}

async fn write(
    mut sink: SplitSink<WebSocket, Message>,
    mut outgoing: mpsc::Receiver<ServerMessage>,
) {
    let mut ping = tokio::time::interval_at(Instant::now() + PING_INTERVAL, PING_INTERVAL);
    loop {
        let message = tokio::select! {
            message = outgoing.recv() => match message {
                Some(message) => Message::Text(encode(&message).into()),
                None => break,
            },
            _ = ping.tick() => Message::Ping(Default::default()),
        };
        if !matches!(timeout(SEND_TIMEOUT, sink.send(message)).await, Ok(Ok(()))) {
            return;
        }
    }
    let _ = timeout(SEND_TIMEOUT, sink.close()).await;
}

fn error(code: ErrorCode, message: &str) -> ServerMessage {
    ServerMessage::Error { code, message: message.to_owned() }
}

fn decode_error(e: &DecodeError) -> ServerMessage {
    let code = match e {
        DecodeError::Version(_) => ErrorCode::UnsupportedVersion,
        DecodeError::Malformed(_) => ErrorCode::BadMessage,
    };
    error(code, &e.to_string())
}
