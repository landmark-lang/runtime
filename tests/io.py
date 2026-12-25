"""Exercise real TTY reads and verify that closing the object restores the terminal."""
import os
import select
import subprocess
import sys
import tempfile
import termios

master, slave = os.openpty()
try:
    original = termios.tcgetattr(slave)
    with tempfile.TemporaryDirectory() as directory:
        with subprocess.Popen([os.path.abspath(sys.argv[1])], stdin=slave, stdout=subprocess.PIPE, cwd=directory) as child:
            try:
                assert select.select([child.stdout], [], [], 5)[0], "no terminal prompt"
                assert child.stdout.readline() == b"ready\n"
                assert not termios.tcgetattr(slave)[3] & termios.ICANON
                os.write(master, b"x")
                assert child.wait(timeout=10) == 0
                assert termios.tcgetattr(slave) == original
            finally:
                if child.poll() is None:
                    child.kill()
finally:
    os.close(master)
    os.close(slave)
