# Bots

A bot is a program that is on the server like a person: it is in a channel, reads and writes
messages, and can move or kick people if it may. Others see it with a robot icon and "(bot)"
behind its name. Bots need a database.

Bots cannot speak or play sound yet; that comes next.

## Creating a bot

On the "Bots" page of the web interface, choose "New bot", give it a name and, if it needs more
than everybody may do, groups. The page then shows the bot's **key** once. Or on the server:

```sh
openspeak-server account bot Helper --group Moderator   # prints the key
openspeak-server account bot-key Helper                 # a new key, the old one stops working
```

The key is the bot's password: keep it out of source code and repositories, for example in an
environment variable. The server stores only a fingerprint of it. If it leaks, make a new one;
the old one stops working at once, and a bot connected with it is disconnected. Disabling a bot
keeps it out until it is enabled again.

Give a bot only the permissions it needs. A bot that kicks people needs `kick`, one that writes
needs `write` in the channel. See [permissions.md](permissions.md).

## In Python

The library in [bots/python](../bots/python) needs Python 3.10 or newer:

```sh
pip install ./bots/python
```

```python
import os
from openspeak_bot import Bot

bot = Bot("voice.example.org:9870", key=os.environ["OPENSPEAK_BOT_KEY"])

@bot.on_join
async def welcome(user):
    if user.channel_id == bot.me.channel_id:
        await bot.send(user.channel_id, f"Welcome, {user.nickname}!")

@bot.command("ping")
async def ping(message, arguments):
    await message.reply("pong")

bot.run()
```

- **Address**: `host:port` uses TLS. For a server without TLS, pass `tls=False`; for one with a
  self-signed certificate, `cafile="ca.pem"`.
- **Events**: `on_ready()` after every connection, `on_message(message)`, `on_join(user)`,
  `on_leave(user)` and `on_move(user, old_channel_id)`. Handlers are `async def`.
- **Commands**: `@bot.command("name")` answers messages like `!name arguments`, in the channel
  and privately. Commands from other bots are ignored, so that bots cannot answer each other
  forever. Another prefix: `Bot(..., prefix="?")`.
- **Messages**: `message.text`, `message.author` (a `User`, or None for a bot that wrote through
  HTTP), `message.author_name`, `message.channel_id`, `message.private`, and `message.reply()`.
- **What the bot knows**: `bot.users` and `bot.channels`, kept up to date, `bot.me`,
  `bot.channel_named()`, `bot.user_named()` and `bot.users_in()`.
- **What it can do**: `send()`, `send_private()`, `join()`, `move()` and `kick()`. The library
  paces messages so that the server does not refuse them.
- **Connection**: when it is lost, the bot connects again by itself, waiting longer each time up
  to a minute. It stops with `BotError` if its key is refused, or if it is kicked or banned.

Two complete bots are in [bots/python/examples](../bots/python/examples): one that greets people
in its channel, and one that rolls dice (`!roll 2d6`).

## In other languages

Bots use the same WebSocket protocol as the voice clients; [protocol.md](protocol.md) describes
it. Send `hello` with `bot_key`, and leave out `media_offer`: a bot without sound needs no media
connection.

## Messages from scripts

A script that only wants to write something, such as a build server, does not have to stay
connected:

```sh
curl -H 'Authorization: Bot osbot_…' -H 'Content-Type: application/json' \
    -d '{"channel_id": 1, "text": "Deployed"}' https://voice.example.org:9870/api/v1/messages
```

The message appears under the bot's name. See [api.md](api.md#messages-from-scripts).
