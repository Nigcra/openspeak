"""Bots for OpenSpeak servers. See docs/bots.md."""

from .bot import Bot, BotError, Channel, Message, User, key_fingerprint
from .player import Player, PlayerError

__all__ = ["Bot", "BotError", "Channel", "Message", "Player", "PlayerError", "User", "key_fingerprint"]
