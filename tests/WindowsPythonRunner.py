"""Run one CTest Python fixture with its selected Windows DLL dependencies."""
import os
from pathlib import Path
import runpy
import sys


def main():
    directories = [line for line in Path(sys.argv[1]).read_text(encoding='utf-8').splitlines() if line]
    # Keep these handles alive until both the fixture and any child processes finish.
    handles = [os.add_dll_directory(path) for path in directories]
    os.environ['PATH'] = os.pathsep.join([*directories, os.environ.get('PATH', '')])
    sys.argv = sys.argv[2:]
    sys.path.insert(0, str(Path(sys.argv[0]).resolve().parent))
    runpy.run_path(sys.argv[0], run_name='__main__')
    return handles


if __name__ == '__main__':
    main()
