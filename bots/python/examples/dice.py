"""Rolls dice: `!roll` for one six-sided die, `!roll 3d20` for three with twenty sides.

    OPENSPEAK_ADDRESS=voice.example.org:9870 OPENSPEAK_BOT_KEY=osbot_… python dice.py

Answers in the channel, or privately when asked privately.
"""

import logging
import os
import re
import secrets

from openspeak_bot import Bot

logging.basicConfig(level=logging.INFO)
bot = Bot(os.environ["OPENSPEAK_ADDRESS"], key=os.environ["OPENSPEAK_BOT_KEY"],
          fingerprint=os.environ.get("OPENSPEAK_FINGERPRINT") or None,
          tls=os.environ.get("OPENSPEAK_TLS", "1") != "0")


def roll(arguments: str) -> str:
    """The result, or raises ValueError with what to write instead."""
    wanted = arguments.strip().lower() or "1d6"
    found = re.fullmatch(r"(\d*)d(\d+)", wanted)
    if not found:
        raise ValueError("Write it like !roll 2d6.")
    count, sides = int(found[1] or 1), int(found[2])
    if not (1 <= count <= 20 and 2 <= sides <= 1000):
        raise ValueError("Up to 20 dice, with 2 to 1000 sides.")
    rolls = [secrets.randbelow(sides) + 1 for _ in range(count)]
    return str(rolls[0]) if count == 1 else f"{' + '.join(map(str, rolls))} = {sum(rolls)}"


@bot.command("roll")
async def roll_command(message, arguments):
    try:
        await message.reply(f"{message.author_name} rolls {roll(arguments)}")
    except ValueError as problem:
        await message.reply(str(problem))


if __name__ == "__main__":
    bot.run()
