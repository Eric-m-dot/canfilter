"""Keep the replay scripts' capture imports working from any directory."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench.capture import CSV_HEADER, DEFAULT_INTERFACES, Frame, format_frame, read_capture

__all__ = ["CSV_HEADER", "DEFAULT_INTERFACES", "Frame", "format_frame", "read_capture"]
