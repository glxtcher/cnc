"""python3 -m confctl"""
import signal
import sys

from .cli import main

if hasattr(signal, "SIGPIPE"):          # `confctl list | head`: exit quietly
    signal.signal(signal.SIGPIPE, signal.SIG_DFL)
sys.exit(main())
