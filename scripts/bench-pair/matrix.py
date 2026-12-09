"""Run three same-session pairs per resolution using the measured acquisition order."""
import subprocess
import sys
from pathlib import Path

runner = Path(__file__).with_name("run.py")
orders = {640: ("venus easy", "easy venus", "easy venus"),
          1920: ("easy venus", "venus easy", "easy venus")}
for width, rounds in orders.items():
    height = 480 if width == 640 else 1080
    for index, pair in enumerate(rounds, 1):
        for backend in pair.split():
            tag = f"r{index}-{width}-{backend}"
            subprocess.run([sys.executable, runner, backend, str(width), str(height), tag], check=True)
