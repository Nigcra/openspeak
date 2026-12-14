//! Who is connected and in which channel. Every change is applied, broadcast and
//! passed to the media plane under one lock, so all clients see the same order.

use std::collections::{BTreeMap, HashMap};
use std::sync::{Mutex, MutexGuard, PoisonError};

use openspeak_media::{MediaHandle, Route};
use openspeak_protocol::{Channel, ChannelId, ErrorCode, ServerMessage, SessionId, User};
use subtle::ConstantTimeEq;
use tokio::sync::mpsc;

/// Messages a client may have outstanding before it is considered stuck.
pub const OUTBOX_CAPACITY: usize = 256;
const MAX_NICKNAME_CHARS: usize = 32;

#[derive(Debug, Clone)]
pub struct HubConfig {
    pub server_name: String,
    /// The first channel is where new users arrive. Must not be empty.
    pub channels: Vec<String>,
    pub password: Option<String>,
    pub max_users: usize,
}

pub struct Hub {
    config: HubConfig,
    channels: BTreeMap<ChannelId, Channel>,
    default_channel: ChannelId,
    media: MediaHandle,
    state: Mutex<State>,
}

#[derive(Default)]
struct State {
    last_id: SessionId,
    sessions: HashMap<SessionId, Session>,
}

struct Session {
    user: User,
    /// Dropping this ends the connection.
    outbox: mpsc::Sender<ServerMessage>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Refusal {
    pub code: ErrorCode,
    pub message: &'static str,
}

const fn refuse(code: ErrorCode, message: &'static str) -> Refusal {
    Refusal { code, message }
}

impl Hub {
    pub fn new(config: HubConfig, media: MediaHandle) -> Self {
        let channels: BTreeMap<_, _> = (1..)
            .zip(&config.channels)
            .map(|(id, name)| (id, Channel { id, name: name.clone() }))
            .collect();
        let default_channel = *channels.keys().next().expect("at least one channel");
        Self { config, channels, default_channel, media, state: Mutex::default() }
    }

    pub fn media(&self) -> &MediaHandle {
        &self.media
    }

    pub fn user_count(&self) -> usize {
        self.lock().sessions.len()
    }

    /// Admits a user and queues their `Welcome`.
    pub fn login(
        &self,
        nickname: &str,
        password: Option<&str>,
        outbox: mpsc::Sender<ServerMessage>,
    ) -> Result<SessionId, Refusal> {
        if let Some(expected) = &self.config.password {
            let given = password.unwrap_or_default();
            if !bool::from(expected.as_bytes().ct_eq(given.as_bytes())) {
                return Err(refuse(ErrorCode::AuthenticationFailed, "wrong server password"));
            }
        }
        let nickname = nickname.trim();
        if !valid_nickname(nickname) {
            return Err(refuse(
                ErrorCode::InvalidNickname,
                "nicknames have 1 to 32 printable characters",
            ));
        }

        let mut state = self.lock();
        if state.sessions.len() >= self.config.max_users {
            return Err(refuse(ErrorCode::ServerFull, "the server is full"));
        }
        let folded = nickname.to_lowercase();
        if state.sessions.values().any(|s| s.user.nickname.to_lowercase() == folded) {
            return Err(refuse(ErrorCode::NicknameInUse, "this nickname is already in use"));
        }

        state.last_id += 1;
        let user = User {
            session_id: state.last_id,
            nickname: nickname.to_owned(),
            channel_id: self.default_channel,
            muted: false,
            deafened: false,
        };
        let id = user.session_id;
        self.broadcast(&mut state, &ServerMessage::UserJoined { user: user.clone() });
        self.media.set_route(id, route(&user));
        state.sessions.insert(id, Session { user, outbox: outbox.clone() });

        let mut users: Vec<_> = state.sessions.values().map(|s| s.user.clone()).collect();
        users.sort_by_key(|u| u.session_id);
        let _ = outbox.try_send(ServerMessage::Welcome {
            session_id: id,
            server_name: self.config.server_name.clone(),
            channels: self.channels.values().cloned().collect(),
            users,
        });
        Ok(id)
    }

    pub fn join(&self, id: SessionId, channel_id: ChannelId) -> Result<(), Refusal> {
        if !self.channels.contains_key(&channel_id) {
            return Err(refuse(ErrorCode::UnknownChannel, "no such channel"));
        }
        self.update(id, |user| {
            let changed = user.channel_id != channel_id;
            user.channel_id = channel_id;
            changed.then_some(ServerMessage::UserMoved { session_id: id, channel_id })
        });
        Ok(())
    }

    pub fn set_state(&self, id: SessionId, muted: bool, deafened: bool) {
        self.update(id, |user| {
            let changed = (user.muted, user.deafened) != (muted, deafened);
            (user.muted, user.deafened) = (muted, deafened);
            changed.then_some(ServerMessage::UserState { session_id: id, muted, deafened })
        });
    }

    /// Safe to call more than once for the same session.
    pub fn remove(&self, id: SessionId) {
        let mut state = self.lock();
        if state.sessions.remove(&id).is_some() {
            self.media.disconnect(id);
            self.broadcast(&mut state, &ServerMessage::UserLeft { session_id: id });
        }
    }

    fn update(&self, id: SessionId, change: impl FnOnce(&mut User) -> Option<ServerMessage>) {
        let mut state = self.lock();
        let Some(session) = state.sessions.get_mut(&id) else { return };
        if let Some(message) = change(&mut session.user) {
            self.media.set_route(id, route(&session.user));
            self.broadcast(&mut state, &message);
        }
    }

    /// A client that does not keep up is dropped instead of slowing everyone down.
    fn broadcast(&self, state: &mut State, message: &ServerMessage) {
        let mut pending = vec![message.clone()];
        while let Some(message) = pending.pop() {
            let stuck: Vec<_> = state
                .sessions
                .iter()
                .filter(|(_, s)| s.outbox.try_send(message.clone()).is_err())
                .map(|(id, _)| *id)
                .collect();
            for session_id in stuck {
                state.sessions.remove(&session_id);
                self.media.disconnect(session_id);
                pending.push(ServerMessage::UserLeft { session_id });
            }
        }
    }

    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

fn route(user: &User) -> Route {
    Route {
        channel: user.channel_id,
        may_speak: !user.muted && !user.deafened,
        may_hear: !user.deafened,
    }
}

/// Nicknames end up in terminals and user lists, so anything that could alter how
/// surrounding text is displayed is refused.
fn valid_nickname(name: &str) -> bool {
    let invisible = |c: char| {
        c.is_control()
            || matches!(c, '\u{200B}'..='\u{200F}' | '\u{2028}'..='\u{202E}'
                | '\u{2060}'..='\u{206F}' | '\u{FEFF}')
    };
    !name.is_empty() && name.chars().count() <= MAX_NICKNAME_CHARS && !name.chars().any(invisible)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nickname_rules() {
        for good in ["Mick", "Jörg 2", "日本"] {
            assert!(valid_nickname(good), "{good}");
        }
        for bad in ["", "a\nb", "\u{1b}[31mred", "evil\u{202E}txt", &"x".repeat(33)] {
            assert!(!valid_nickname(bad), "{bad:?}");
        }
    }
}
