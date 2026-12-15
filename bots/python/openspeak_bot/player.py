"""Plays files and web streams through a bot. ffmpeg turns them into Opus, the server passes
that on to the bot's channel like speech."""

from __future__ import annotations

import asyncio
import logging
import os
import shutil
import time
from pathlib import Path
from typing import TYPE_CHECKING, AsyncIterator

if TYPE_CHECKING:
    from .bot import Bot

log = logging.getLogger("openspeak_bot")

SAMPLE_RATE = 48000
FRAME_SAMPLES = 960  # 20 ms
# Sent ahead of time to bridge delays on the way, well below what the server queues (1 s).
LEAD = 0.2


class PlayerError(Exception):
    """A source that cannot be played, or ffmpeg is missing."""


def ffmpeg_program() -> str:
    program = os.environ.get("OPENSPEAK_FFMPEG") or shutil.which("ffmpeg")
    if not program:
        raise PlayerError("ffmpeg is needed to play sound; install it or set OPENSPEAK_FFMPEG")
    return program


def source_arguments(source: str | os.PathLike[str]) -> list[str]:
    """What ffmpeg is told to read. Links must be http(s), anything else is a local file:
    ffmpeg understands many more kinds of addresses, and some of them read other files."""
    text = os.fspath(source)
    if "://" in text:
        if not text.lower().startswith(("http://", "https://")):
            raise PlayerError("only http and https links can be played")
        return ["-protocol_whitelist", "http,https,tcp,tls,crypto", "-i", text]
    path = Path(text).resolve()
    if not path.is_file():
        raise PlayerError(f"no such file: {path}")
    return ["-protocol_whitelist", "file", "-i", f"file:{path}"]


async def ogg_packets(stream: asyncio.StreamReader) -> AsyncIterator[bytes]:
    """The packets in an Ogg stream (RFC 3533), without the two Opus headers."""
    packet = b""
    count = 0
    while True:
        try:
            header = await stream.readexactly(27)
        except asyncio.IncompleteReadError:
            return
        if header[:4] != b"OggS":
            raise PlayerError("ffmpeg sent something other than Ogg")
        segments = await stream.readexactly(header[26])
        data = await stream.readexactly(sum(segments))
        position = 0
        for size in segments:
            packet += data[position : position + size]
            position += size
            if size < 255:  # The packet ends here.
                if count >= 2:  # OpusHead and OpusTags come first.
                    yield packet
                count += 1
                packet = b""


class Player:
    """What a bot plays. One thing at a time; `Bot.play` starts it."""

    def __init__(self, bot: Bot):
        self._bot = bot
        self._volume = 1.0
        self._task: asyncio.Task[None] | None = None
        self._process: asyncio.subprocess.Process | None = None
        self._source: str | os.PathLike[str] | None = None
        self._position = 0.0  # Seconds played of the current source.
        self._paused = False
        self._restart = asyncio.Event()
        self._resumed = asyncio.Event()
        self._resumed.set()

    @property
    def playing(self) -> bool:
        return self._task is not None and not self._task.done()

    @property
    def paused(self) -> bool:
        return self.playing and self._paused

    @property
    def position(self) -> float:
        """Seconds played of what is playing."""
        return self._position

    @property
    def volume(self) -> float:
        return self._volume

    @volume.setter
    def volume(self, volume: float) -> None:
        """1 is the original volume, 0 silence, up to 2 for quiet sources."""
        volume = min(max(float(volume), 0.0), 2.0)
        if volume != self._volume:
            self._volume = volume
            self._restart.set()  # ffmpeg applies it; it continues where it was.

    def play(self, source: str | os.PathLike[str]) -> asyncio.Task[None]:
        """Stops what is playing and starts `source`: a file, or an http(s) link such as web
        radio. Await the result to wait until it has ended, or do not to go on meanwhile."""
        source_arguments(source)  # Refuses what cannot be played at once.
        ffmpeg_program()
        self.stop()
        self._source, self._position, self._paused = source, 0.0, False
        self._resumed.set()
        self._task = asyncio.create_task(self._run(source))
        return self._task

    def pause(self) -> None:
        if self.playing and not self._paused:
            self._paused = True
            self._resumed.clear()
            self._restart.set()

    def resume(self) -> None:
        if self._paused:
            self._paused = False
            self._resumed.set()

    def stop(self) -> None:
        if self._task and not self._task.done():
            self._task.cancel()
        self._task = None
        self._kill()

    def _kill(self) -> None:
        if self._process and self._process.returncode is None:
            self._process.kill()
        self._process = None

    async def _run(self, source: str | os.PathLike[str]) -> None:
        try:
            while True:
                await self._resumed.wait()
                self._restart.clear()
                if await self._stream(source):
                    return  # The end of the source.
        finally:
            self._kill()

    async def _stream(self, source: str | os.PathLike[str]) -> bool:
        """Plays until the source ends (True) or something asks for a restart (False)."""
        live = "://" in os.fspath(source)
        start = [] if live or self._position == 0 else ["-ss", f"{self._position:.3f}"]
        self._kill()  # What played before a pause or a change of volume.
        self._process = await asyncio.create_subprocess_exec(
            ffmpeg_program(), "-hide_banner", "-loglevel", "error", "-nostdin",
            *start, *source_arguments(source),
            "-vn", "-af", f"volume={self._volume:.3f}",
            "-c:a", "libopus", "-b:a", "128k", "-ac", "2", "-ar", str(SAMPLE_RATE),
            "-frame_duration", "20", "-application", "audio",
            "-f", "ogg", "-page_duration", "20000", "pipe:1",
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
        )
        process = self._process
        assert process.stdout is not None
        began, sent = time.monotonic(), 0.0
        async for packet in ogg_packets(process.stdout):
            if self._restart.is_set():
                return False
            await self._bot._send_sound(packet)
            sent += FRAME_SAMPLES / SAMPLE_RATE
            self._position += FRAME_SAMPLES / SAMPLE_RATE
            ahead = sent - (time.monotonic() - began)
            if ahead > LEAD:
                await asyncio.sleep(ahead - LEAD)
            if not self._bot.connected:
                # Whatever was sent meanwhile is lost; time starts anew once back.
                await self._bot._connected.wait()
                began, sent = time.monotonic(), 0.0
        errors = (await process.stderr.read()).decode(errors="replace").strip() if process.stderr else ""
        await process.wait()
        if self._restart.is_set():
            return False
        if process.returncode not in (0, None) and errors:
            raise PlayerError(f"ffmpeg cannot play {os.fspath(source)}: {errors.splitlines()[-1]}")
        return True

