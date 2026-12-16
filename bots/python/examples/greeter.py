"""Greets everybody who comes into the bot's channel.

    OPENSPEAK_ADDRESS=voice.example.org:9870 OPENSPEAK_BOT_KEY=osbot_… python greeter.py

The bot needs the permission to write in its channel. Set OPENSPEAK_CHANNEL to the name of the
channel it should wait in; without, it stays where the server puts it.
"""

import logging
import os

from openspeak_bot import Bot

logging.basicConfig(level=logging.INFO)
bot = Bot(os.environ["OPENSPEAK_ADDRESS"], key=os.environ["OPENSPEAK_BOT_KEY"],
          fingerprint=os.environ.get("OPENSPEAK_FINGERPRINT") or None,
          tls=os.environ.get("OPENSPEAK_TLS", "1") != "0")


@bot.on_ready
async def go_to_channel():
    wanted = os.environ.get("OPENSPEAK_CHANNEL")
    channel = bot.channel_named(wanted) if wanted else None
    if channel and bot.me and bot.me.channel_id != channel.id:
        await bot.join(channel.id)


async def greet(user):
    if bot.me and user.channel_id == bot.me.channel_id and user.session_id != bot.session_id:
        await bot.send(user.channel_id, f"Welcome, {user.nickname}!")


@bot.on_join
async def joined(user):
    await greet(user)


@bot.on_move
async def moved(user, old_channel_id):
    await greet(user)


if __name__ == "__main__":
    bot.run()
