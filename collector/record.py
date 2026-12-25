# SPDX-License-Identifier: AGPL-3.0-or-later
"""The one place the collector imports the record codec (tools/cell_record.py)."""
import sys
from pathlib import Path

_TOOLS = str(Path(__file__).resolve().parents[1] / "tools")
if _TOOLS not in sys.path:
    sys.path.append(_TOOLS)

import cell_record as cr  # noqa: E402

__all__ = ["cr"]
