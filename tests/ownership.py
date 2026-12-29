"""Check each rejected lifetime operation in a separate runtime instance."""
import subprocess
import sys

for action, expected in (
    ("free-managed", "Use lm_region_release"),
    ("retire-managed", "Use lm_region_release"),
    ("retain-native", "Native lifetime is not a Landmark Context"),
    ("release-native", "Native lifetime is not a Landmark Context"),
):
    run = subprocess.run([sys.argv[1], action], capture_output=True, text=True, timeout=5)
    assert run.returncode == 1 and expected in run.stderr, (action, run.returncode, run.stderr)
