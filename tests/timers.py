"""Exercise the native callback scheduler with both pipe and file destinations."""
import re
import subprocess
import sys
import tempfile


def verify(data):
    lines = data.decode("utf-8").splitlines()
    assert len(lines) == 8 and b"\0" not in data, data
    assert [re.search(r"Task (\w) ", line).group(1) for line in lines[2:]] == list("ABCBAC"), data
    assert all("sleeping..." in line for line in lines[2:5]), data
    assert all("DONE" in line for line in lines[5:]), data


command = [sys.argv[1]]
verify(subprocess.check_output(command, timeout=10))
with tempfile.TemporaryFile() as output:
    subprocess.run(command, stdout=output, timeout=10, check=True)
    output.seek(0)
    verify(output.read())
