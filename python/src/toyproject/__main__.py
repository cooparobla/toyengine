"""Entry point for `python -m toyproject`, the `toyproject` script and the `toy` script.

The command line itself is `toyproject.cli` -- project management in
`toyproject.cli.manage`, the asset commands in `toyproject.cli.assets`.
"""

import sys

from .cli import main

if __name__ == "__main__":
    sys.exit(main())
