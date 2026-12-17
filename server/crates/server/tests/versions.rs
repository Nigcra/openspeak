//! Clients of other versions learn which one the server needs.

mod common;

use common::{Signaling, start_server};
use openspeak_protocol::{ClientMessage, ErrorCode, OLDEST_CLIENT, ServerMessage};

#[tokio::test]
async fn clients_that_are_too_old_learn_which_version_would_do() {
    let server = start_server(None).await;

    // A client of an earlier protocol.
    let mut old = Signaling::open(server).await;
    old.send_raw(r#"{"v":1,"type":"hello","data":{"nickname":"Old"}}"#).await;
    let Some(ServerMessage::Error { code, client, .. }) = old.recv().await else {
        panic!("expected an error");
    };
    assert_eq!(code, ErrorCode::UnsupportedVersion);
    assert_eq!(client.as_deref(), Some(OLDEST_CLIENT));

    // One that speaks the protocol but has no profile, like before profiles.
    let mut plain = Signaling::open(server).await;
    plain
        .send(&ClientMessage::Hello {
            nickname: "Plain".into(),
            password: None,
            identity: None,
            account_password: None,
            bot_key: None,
            h264: false,
        })
        .await;
    let Some(ServerMessage::Error { code, client, .. }) = plain.recv().await else {
        panic!("expected an error");
    };
    assert_eq!(code, ErrorCode::ProfileRequired);
    assert_eq!(client.as_deref(), Some(OLDEST_CLIENT));
}

#[tokio::test]
async fn other_errors_name_no_version() {
    let server = start_server(None).await;
    let mut ws = Signaling::open(server).await;
    ws.send_raw(r#"{"v":2,"type":"chat","data":{}}"#).await;
    let Some(ServerMessage::Error { code, client, .. }) = ws.recv().await else {
        panic!("expected an error");
    };
    assert_ne!(code, ErrorCode::UnsupportedVersion);
    assert_eq!(client, None);
}

#[tokio::test]
async fn pings_are_answered_with_their_id() {
    let server = start_server(None).await;
    let mut ws = Signaling::open(server).await;
    let ServerMessage::Welcome { ping, .. } = ws.login("Pinger", None).await else {
        panic!("expected a welcome");
    };
    assert!(ping, "the welcome says that pings are answered");
    for id in [1, 2, u32::MAX] {
        ws.send(&ClientMessage::Ping { id }).await;
        let pong = ws.recv_until(|m| match m {
            ServerMessage::Pong { id } => Some(id),
            _ => None,
        });
        assert_eq!(pong.await, id);
    }
}
