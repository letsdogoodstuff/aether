"""Runs a command with a time limit and ends its whole process group when it passes (macOS has no `timeout`).

    python3 timed.py SECONDS command [args...]       exit 124: the limit was reached
"""
import os
import signal
import subprocess
import sys


LIVE = set()  # process groups that are running, for an interrupt that reaches another thread


def end_all():
    for pid in list(LIVE):
        try:
            os.killpg(pid, signal.SIGTERM)
        except ProcessLookupError:
            pass


def run(command, seconds, **kw):
    """As subprocess.run, but the limit covers children of the command too. Returns (code or 124, stdout, stderr)."""
    p = subprocess.Popen(command, start_new_session=True, **kw)
    LIVE.add(p.pid)
    try:
        out, err = p.communicate(timeout=seconds)
        return p.returncode, out, err
    except BaseException as error:  # also an interrupt: nothing may stay behind holding the GPU
        for sig in (signal.SIGTERM, signal.SIGKILL):
            try:
                os.killpg(p.pid, sig)
            except ProcessLookupError:
                pass
            try:
                out, err = p.communicate(timeout=5)
                break
            except subprocess.TimeoutExpired:
                out = err = None
        if isinstance(error, subprocess.TimeoutExpired):
            return 124, out, err
        raise
    finally:
        LIVE.discard(p.pid)


if __name__ == "__main__":
    sys.exit(run(sys.argv[2:], float(sys.argv[1]))[0])
