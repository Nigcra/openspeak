//! Voice and logins of a server without a database.

mod common;

use std::time::Duration;

use common::{Client, LOBBY, Signaling, TALK, say, start_server};
use openspeak_protocol::{ClientMessage, ErrorCode, ServerMessage};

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
    assert_eq!(first.error().await, ErrorCode::MediaFailed);
    first.send(&ClientMessage::Join { channel_id: 99 }).await;
    assert_eq!(first.error().await, ErrorCode::UnknownChannel);
}

#[tokio::test]
async fn temporary_channels_live_as_long_as_somebody_is_in_them() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;

    let create = ClientMessage::CreateChannel { name: "Den".into(), temporary: true };
    a.ws.send(&create).await;
    let den =
        b.ws.recv_until(|m| match m {
            ServerMessage::ChannelCreated { channel } => Some(channel),
            _ => None,
        })
        .await;
    assert!(den.temporary && den.name == "Den");
    a.await_own(|m| matches!(m, ServerMessage::UserMoved { .. })).await;
    b.join(den.id).await;
    assert_eq!(say(&mut a, b"hi", [&mut b]).await, [vec![(a.id, b"hi".to_vec())]]);

    a.join(LOBBY).await;
    b.join(LOBBY).await;
    let removed = |m| match m {
        ServerMessage::ChannelRemoved { channel_id } => Some(channel_id),
        _ => None,
    };
    assert_eq!(b.ws.recv_until(removed).await, den.id);
    b.ws.send(&ClientMessage::Join { channel_id: den.id }).await;
    assert_eq!(b.ws.error().await, ErrorCode::UnknownChannel);

    // Everything that is stored needs rights that nobody has without a database.
    for message in [
        ClientMessage::CreateChannel { name: "Den".into(), temporary: false },
        ClientMessage::DeleteChannel { channel_id: TALK },
        ClientMessage::Kick { session_id: b.id, reason: String::new() },
        ClientMessage::Ban { session_id: b.id, reason: String::new(), minutes: None },
        ClientMessage::MoveUser { session_id: b.id, channel_id: TALK },
    ] {
        a.ws.send(&message).await;
        assert_eq!(a.ws.error().await, ErrorCode::PermissionDenied, "{message:?}");
    }
}

#[tokio::test]
async fn guessing_passwords_is_limited() {
    let server = start_server(Some("secret")).await;
    let mut codes = vec![];
    for _ in 0..11 {
        let mut ws = Signaling::open(server).await;
        let ServerMessage::Error { code, .. } = ws.login("a", Some("guess")).await else {
            panic!("let in");
        };
        codes.push(code);
    }
    assert_eq!(codes[9], ErrorCode::AuthenticationFailed);
    assert_eq!(codes[10], ErrorCode::TooManyAttempts);
}
