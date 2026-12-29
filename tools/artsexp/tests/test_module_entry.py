"""`python -m artsexp` is the command: a detached campaign re-executes itself
that way when it was not started through the installed script."""

from __future__ import annotations

import subprocess
import sys


def test_the_package_runs_as_a_module():
    done = subprocess.run(
        [sys.executable, "-m", "artsexp", "--help"],
        capture_output=True, text=True, check=False,
    )
    assert done.returncode == 0, done.stderr
    assert "watch" in done.stdout
