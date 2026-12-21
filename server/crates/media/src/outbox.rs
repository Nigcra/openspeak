//! Datagrams collected while handling what arrived, sent together afterwards: on Linux with one
//! system call for many of them, which is most of what forwarding costs.

use std::net::SocketAddr;

use tokio::net::UdpSocket;
use tracing::debug;

#[derive(Default)]
pub struct Outbox {
    packets: Vec<(SocketAddr, Vec<u8>)>,
}

impl Outbox {
    pub fn push(&mut self, to: SocketAddr, datagram: Vec<u8>) {
        self.packets.push((to, datagram));
    }

    /// Sends everything. UDP is allowed to fail; ICE notices if a path is really gone.
    pub async fn send(&mut self, socket: &UdpSocket) {
        if self.packets.is_empty() {
            return;
        }
        send_all(socket, &self.packets).await;
        self.packets.clear();
    }
}

#[cfg(not(target_os = "linux"))]
async fn send_all(socket: &UdpSocket, packets: &[(SocketAddr, Vec<u8>)]) {
    for (to, datagram) in packets {
        if let Err(e) = socket.send_to(datagram, to).await {
            debug!("sending to {to} failed: {e}");
        }
    }
}

#[cfg(target_os = "linux")]
async fn send_all(socket: &UdpSocket, packets: &[(SocketAddr, Vec<u8>)]) {
    use std::io::{self, IoSlice};
    use std::os::fd::AsRawFd;

    use nix::sys::socket::{ControlMessage, MsgFlags, MultiHeaders, SockaddrStorage, sendmmsg};
    use tokio::io::Interest;

    /// What one call takes at most.
    const BATCH: usize = 64;

    let mut rest = packets;
    while !rest.is_empty() {
        let batch = &rest[..rest.len().min(BATCH)];
        let sent = socket
            .async_io(Interest::WRITABLE, || {
                let slices: Vec<[IoSlice<'_>; 1]> =
                    batch.iter().map(|(_, d)| [IoSlice::new(d)]).collect();
                let addresses: Vec<Option<SockaddrStorage>> =
                    batch.iter().map(|(to, _)| Some(SockaddrStorage::from(*to))).collect();
                let mut headers = MultiHeaders::<SockaddrStorage>::preallocate(batch.len(), None);
                let none: [ControlMessage<'_>; 0] = [];
                sendmmsg(
                    socket.as_raw_fd(),
                    &mut headers,
                    &slices,
                    &addresses,
                    none,
                    MsgFlags::empty(),
                )
                .map(Iterator::count)
                .map_err(io::Error::from)
            })
            .await;
        rest = match sent {
            Ok(n) if n > 0 => &rest[n..],
            // The first datagram could not be sent at all; the others may still go.
            Ok(_) => &rest[1..],
            Err(e) => {
                debug!("sending to {} failed: {e}", rest[0].0);
                &rest[1..]
            }
        };
    }
}
