use std::net::{IpAddr, SocketAddr};
use std::path::PathBuf;

use anyhow::{Context, ensure};
use axum_server::tls_rustls::RustlsConfig;
use clap::Parser;
use openspeak_server::{app, detect_ip, hub::HubConfig};
use tokio::net::UdpSocket;
use tracing::{info, warn};
use tracing_subscriber::EnvFilter;

/// Self-hosted OpenSpeak voice server.
#[derive(Parser)]
#[command(version)]
struct Args {
    /// TCP address for signaling (WebSocket, /healthz, /metrics)
    #[arg(long, env = "OPENSPEAK_LISTEN", default_value = "127.0.0.1:9870")]
    listen: SocketAddr,
    /// UDP port for voice, on the same IP address as --listen
    #[arg(long, env = "OPENSPEAK_MEDIA_PORT", default_value_t = 9871)]
    media_port: u16,
    /// IP address clients send voice to; needed behind NAT [default: detected]
    #[arg(long, env = "OPENSPEAK_ADVERTISE_IP")]
    advertise_ip: Option<IpAddr>,
    /// PEM certificate chain; enables TLS together with --tls-key
    #[arg(long, env = "OPENSPEAK_TLS_CERT", requires = "tls_key")]
    tls_cert: Option<PathBuf>,
    /// PEM private key
    #[arg(long, env = "OPENSPEAK_TLS_KEY", requires = "tls_cert")]
    tls_key: Option<PathBuf>,
    #[arg(long, env = "OPENSPEAK_NAME", default_value = "OpenSpeak")]
    name: String,
    /// Channel to create; repeat for more. Users arrive in the first one
    #[arg(long = "channel", default_values = ["Lobby", "Talk", "AFK"])]
    channels: Vec<String>,
    /// Password required to connect
    #[arg(long, env = "OPENSPEAK_PASSWORD", hide_env_values = true)]
    password: Option<String>,
    #[arg(long, env = "OPENSPEAK_MAX_USERS", default_value_t = 64)]
    max_users: usize,
}

#[tokio::main]
async fn main() -> anyhow::Result<()> {
    tracing_subscriber::fmt()
        .with_env_filter(
            EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| EnvFilter::new("info,str0m=warn,is=warn,dimpl=warn")),
        )
        .init();
    let args = Args::parse();
    ensure!(args.password.as_deref() != Some(""), "the password must not be empty");

    let ip = args.listen.ip();
    let socket = UdpSocket::bind((ip, args.media_port))
        .await
        .with_context(|| format!("cannot open UDP port {}", args.media_port))?;
    let advertised_ip = match args.advertise_ip {
        Some(ip) => ip,
        None if ip.is_unspecified() => detect_ip().await,
        None => ip,
    };
    let advertised = SocketAddr::new(advertised_ip, socket.local_addr()?.port());

    let config = HubConfig {
        server_name: args.name,
        channels: args.channels,
        password: args.password,
        max_users: args.max_users,
    };
    if !ip.is_loopback() {
        if args.tls_cert.is_none() {
            warn!("TLS is off: anyone on the network path can read passwords and intercept voice");
        }
        if config.password.is_none() {
            warn!("no password set: anyone who can reach this server can join");
        }
    }
    let app = app(config, socket, advertised).into_make_service();
    let handle = axum_server::Handle::new();
    tokio::spawn({
        let handle = handle.clone();
        async move {
            if tokio::signal::ctrl_c().await.is_ok() {
                info!("shutting down");
                handle.shutdown();
            }
        }
    });

    let scheme = if args.tls_cert.is_some() { "wss" } else { "ws" };
    info!("listening on {scheme}://{}/ws, voice on udp://{advertised}", args.listen);
    match args.tls_cert.zip(args.tls_key) {
        Some((cert, key)) => {
            let tls = RustlsConfig::from_pem_file(cert, key)
                .await
                .context("cannot load the TLS certificate or key")?;
            axum_server::bind_rustls(args.listen, tls).handle(handle).serve(app).await
        }
        None => axum_server::bind(args.listen).handle(handle).serve(app).await,
    }
    .with_context(|| format!("cannot serve on {}", args.listen))
}
