//! Whoever floods the server is disconnected, or refused, and everybody else goes on.

mod common;

use common::{Client, LOBBY, Signaling, start_server};
use openspeak_protocol::{ClientMessage, ErrorCode, ServerMessage};

/// Reads until the server closes the connection; the last error is why.
async fn closed_because(ws: &mut Signaling) -> Option<ErrorCode> {
    let mut last = None;
    while let Some(message) = ws.recv().await {
        if let ServerMessage::Error { code, .. } = message {
            last = Some(code);
        }
    }
    last
}

#[tokio::test]
async fn muting_on_and_off_again_and_again_disconnects() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    let a_id = a.id;

    // People toggle a few times; this is a script.
    for n in 0..40 {
        let muted = n % 2 == 0;
        a.ws.send(&ClientMessage::SetState { muted, deafened: false, away: false }).await;
    }
    assert_eq!(closed_because(&mut a.ws).await, Some(ErrorCode::TooManyMessages));

    // The others were told about some of it, then that it left.
    let mut told = 0;
    b.ws.recv_until(|m| match m {
        ServerMessage::UserState { session_id, .. } if session_id == a_id => {
            told += 1;
            None
        }
        ServerMessage::UserLeft { session_id } if session_id == a_id => Some(()),
        _ => None,
    })
    .await;
    assert!((1..=20).contains(&told), "{told} changes reached the others");

    // Nothing else changes for them.
    b.set_state(true, false).await;
}

#[tokio::test]
async fn saying_the_same_again_and_again_is_not_a_change() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    for _ in 0..40 {
        a.ws.send(&ClientMessage::SetState { muted: false, deafened: false, away: false }).await;
    }
    // Still connected.
    a.set_state(true, false).await;
}

#[tokio::test]
async fn too_many_messages_of_any_kind_disconnect() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    let mut b = Client::connect(server, "b").await;
    // Each only gets an error, but there are far too many.
    for _ in 0..250 {
        a.ws.send(&ClientMessage::Join { channel_id: 99 }).await;
    }
    assert_eq!(closed_because(&mut a.ws).await, Some(ErrorCode::TooManyMessages));
    b.set_state(true, false).await;
}

#[tokio::test]
async fn temporary_channels_count_as_changing_the_channel() {
    let server = start_server(None).await;
    let mut a = Client::connect(server, "a").await;
    // The default allows five changes in 30 seconds.
    let mut created = 0;
    let refused = loop {
        let den =
            ClientMessage::CreateChannel { name: "Den".into(), temporary: true, parent_id: None };
        a.ws.send(&den).await;
        let a_id = a.id;
        let outcome =
            a.ws.recv_until(|m| match m {
                ServerMessage::UserMoved { session_id, .. } if session_id == a_id => Some(None),
                ServerMessage::Error { code, .. } => Some(Some(code)),
                _ => None,
            })
            .await;
        match outcome {
            None => created += 1,
            Some(code) => break code,
        }
        assert!(created <= 5, "more temporary channels than changes allowed");
    };
    assert_eq!(refused, ErrorCode::TooManyChannelChanges);
    assert_eq!(created, 5);
    // Joining is limited the same way, as it was already used up.
    a.ws.send(&ClientMessage::Join { channel_id: LOBBY }).await;
    assert_eq!(a.ws.error().await, ErrorCode::TooManyChannelChanges);
}
