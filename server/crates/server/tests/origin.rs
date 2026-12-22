//! Browsers let the page of any site connect a WebSocket to anywhere. The server refuses those of
//! other sites; clients and bots do not say where they are from and get in.

mod common;

use std::net::SocketAddr;

use common::{Signaling, start_server};
use openspeak_protocol::ServerMessage;
use tokio_tungstenite::tungstenite::Error;
use tokio_tungstenite::tungstenite::client::IntoClientRequest;

/// The status the server answers with to a page from `origin` that connects to it as `host`.
async fn status(server: SocketAddr, host: &str, origin: &str) -> u16 {
    let mut request = format!("ws://{server}/ws").into_client_request().unwrap();
    request.headers_mut().insert("host", host.parse().unwrap());
    request.headers_mut().insert("origin", origin.parse().unwrap());
    match tokio_tungstenite::connect_async(request).await {
        Ok((_, answer)) => answer.status().as_u16(),
        Err(Error::Http(answer)) => answer.status().as_u16(),
        Err(e) => panic!("{e}"),
    }
}

#[tokio::test]
async fn pages_of_other_sites_do_not_get_in() {
    let server = start_server(None).await;
    let here = server.to_string();
    for origin in [
        "https://elsewhere.example",
        // Another port is another site, and a name that only looks similar as well.
        "https://127.0.0.1:1",
        "https://127.0.0.1",
        &format!("https://{here}.elsewhere.example"),
        // Pages from a file or in a sandbox.
        "null",
        "file://",
        "",
    ] {
        assert_eq!(status(server, &here, origin).await, 403, "{origin}");
    }
}

#[tokio::test]
async fn the_own_address_is_no_other_site() {
    let server = start_server(None).await;
    for (host, origin) in [
        ("voice.example:9870", "https://voice.example:9870"),
        ("Voice.example:9870", "https://voice.example:9870"),
        ("127.0.0.1:9870", "http://127.0.0.1:9870"),
        ("[::1]:9870", "http://[::1]:9870"),
        // Behind a proxy on the usual port, which passes the name on with it or without.
        ("voice.example", "https://voice.example"),
        ("voice.example:443", "https://voice.example"),
        ("voice.example:80", "http://voice.example"),
    ] {
        assert_eq!(status(server, host, origin).await, 101, "{origin} at {host}");
    }
}

#[tokio::test]
async fn clients_and_bots_say_nothing_and_get_in() {
    let server = start_server(None).await;
    let mut ws = Signaling::open(server).await;
    assert!(matches!(ws.login("Alice", None).await, ServerMessage::Welcome { .. }));
}
