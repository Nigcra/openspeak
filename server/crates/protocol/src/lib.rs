//! Control-plane messages. The wire format is documented in `docs/protocol.md`;
//! every message is a JSON object `{"v": 1, "type": "...", "data": {...}}`.

use serde::{Deserialize, Serialize, de::DeserializeOwned};

/// Bumped on every incompatible change to a message.
pub const PROTOCOL_VERSION: u32 = 1;

/// RTP payload type of Opus. Fixed, so packets can be forwarded unmodified.
pub const OPUS_PAYLOAD_TYPE: u8 = 111;

/// Identifies one connection. Also sent as the RTP CSRC of forwarded packets,
/// which is how receivers know who is speaking.
pub type SessionId = u32;
pub type ChannelId = u32;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", content = "data", rename_all = "snake_case")]
pub enum ClientMessage {
    /// Must be the first message on a connection.
    Hello {
        nickname: String,
        #[serde(default)]
        password: Option<String>,
    },
    Join {
        channel_id: ChannelId,
    },
    /// SDP offer for the one media session of this connection.
    MediaOffer {
        sdp: String,
    },
    SetState {
        muted: bool,
        deafened: bool,
    },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", content = "data", rename_all = "snake_case")]
pub enum ServerMessage {
    Welcome {
        session_id: SessionId,
        server_name: String,
        channels: Vec<Channel>,
        /// Everyone connected, including the receiver of this message.
        users: Vec<User>,
    },
    MediaAnswer {
        sdp: String,
    },
    UserJoined {
        user: User,
    },
    UserLeft {
        session_id: SessionId,
    },
    UserMoved {
        session_id: SessionId,
        channel_id: ChannelId,
    },
    UserState {
        session_id: SessionId,
        muted: bool,
        deafened: bool,
    },
    Error {
        code: ErrorCode,
        message: String,
    },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Channel {
    pub id: ChannelId,
    pub name: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct User {
    pub session_id: SessionId,
    pub nickname: String,
    pub channel_id: ChannelId,
    pub muted: bool,
    pub deafened: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ErrorCode {
    UnsupportedVersion,
    BadMessage,
    NotAuthenticated,
    AuthenticationFailed,
    InvalidNickname,
    NicknameInUse,
    ServerFull,
    UnknownChannel,
    MediaFailed,
}

#[derive(Debug, thiserror::Error)]
pub enum DecodeError {
    #[error("protocol version {0} is not supported, expected {PROTOCOL_VERSION}")]
    Version(u32),
    #[error("malformed message: {0}")]
    Malformed(#[from] serde_json::Error),
}

#[derive(Serialize)]
struct Envelope<'a, T> {
    v: u32,
    #[serde(flatten)]
    message: &'a T,
}

#[derive(Deserialize)]
struct VersionOnly {
    v: u32,
}

pub fn encode<T: Serialize>(message: &T) -> String {
    serde_json::to_string(&Envelope { v: PROTOCOL_VERSION, message })
        .expect("protocol messages always serialize")
}

/// The version is checked first, so a newer peer gets a version error rather
/// than a confusing complaint about an unknown message.
pub fn decode<T: DeserializeOwned>(text: &str) -> Result<T, DecodeError> {
    let VersionOnly { v } = serde_json::from_str(text)?;
    if v != PROTOCOL_VERSION {
        return Err(DecodeError::Version(v));
    }
    Ok(serde_json::from_str(text)?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wire_format_is_stable() {
        let text = encode(&ClientMessage::Join { channel_id: 3 });
        assert_eq!(text, r#"{"v":1,"type":"join","data":{"channel_id":3}}"#);
        assert_eq!(decode::<ClientMessage>(&text).unwrap(), ClientMessage::Join { channel_id: 3 });
    }

    #[test]
    fn version_is_checked_before_content() {
        let err = decode::<ClientMessage>(r#"{"v":2,"type":"from_the_future"}"#).unwrap_err();
        assert!(matches!(err, DecodeError::Version(2)));
    }

    #[test]
    fn rejects_missing_version_and_unknown_type() {
        for text in [r#"{"type":"join","data":{"channel_id":3}}"#, r#"{"v":1,"type":"nope"}"#, "x"]
        {
            assert!(matches!(decode::<ClientMessage>(text), Err(DecodeError::Malformed(_))));
        }
    }
}
