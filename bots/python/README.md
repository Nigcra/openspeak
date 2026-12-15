# openspeak-bot

Bots for [OpenSpeak](../../README.md) servers, in Python. A bot is an account that logs in with a
key instead of a password; an administrator creates it on the "Bots" page of the server's web
interface or with `openspeak-server account bot <name>`.

```python
from openspeak_bot import Bot

bot = Bot("voice.example.org:9870", key="osbot_…")

@bot.command("hello")
async def hello(message, arguments):
    await message.reply(f"Hello, {message.author_name}!")

bot.run()
```

```
pip install ./bots/python
```

See [docs/bots.md](../../docs/bots.md) for everything else, and `examples/` for two complete bots.
