"""Native math functions use the same compiled wrappers as the target package."""
import subprocess
import sys
assert subprocess.run([sys.argv[1]]).returncode==0
assert subprocess.run([sys.argv[1],'overflow']).returncode==134
print('math scalar results, IEEE cases and checked integer overflow passed')
