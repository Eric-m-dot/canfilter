"""Compile the firmware modules and execute host tests in disposable directories."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'board'
CORE = BOARD / 'Core'
TESTS = ROOT / 'tests'
CASES = {
    'watchdog': ['watchdog'],
    'configuration': ['configuration'],
    'control': ['control'],
    'flash_layout': [],
    'maintenance': ['configuration', 'maintenance', 'operating_state'],
    'transport': ['isotp', 'can_queue', 'diagnostics'],
    'gateway': ['watchdog', 'operating_state', 'maintenance', 'control', 'isotp', 'can_queue', 'diagnostics'],
}


def compiler():
    if os.environ.get('CC'):
        return os.environ['CC']
    if os.name != 'nt':
        return 'cc'
    if not shutil.which('cl'):
        vswhere = Path(os.environ['ProgramFiles(x86)']) / 'Microsoft Visual Studio/Installer/vswhere.exe'
        vs = subprocess.check_output([vswhere, '-latest', '-products', '*', '-requires',
                                      'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
                                      '-property', 'installationPath'], text=True).strip()
        dev = Path(vs) / 'Common7/Tools/VsDevCmd.bat'
        env = subprocess.check_output(f'call "{dev}" -arch=x64 -no_logo && set',
                                      shell=True, text=True, errors='replace')
        for line in env.splitlines():
            name, _, value = line.partition('=')
            if name.upper() in {'PATH', 'INCLUDE', 'LIB', 'LIBPATH'}:
                os.environ[name] = value
    return 'cl'


def run():
    cc = compiler()
    msvc = Path(cc).stem.lower() == 'cl'
    with tempfile.TemporaryDirectory(prefix="canfilter-") as tmp:
        for debug in (False, True):
            print('Host debug' if debug else 'Host release', flush=True)
            for name, modules in CASES.items():
                exe = Path(tmp) / (name + ('.exe' if os.name == 'nt' else ''))
                flags = (['/nologo', '/std:c11', '/W4', '/WX', '/Od' if debug else '/O2',
                          f'/Fe:{exe}'] if msvc else
                         ['-std=c11', '-Wall', '-Wextra', '-Werror', '-O0' if debug else '-O2',
                          '-o', str(exe)])
                if debug:
                    flags.append('-DDEBUG=1')
                if 'configuration' in modules:
                    flags.append('-DCONFIGURATION_HOST_TEST')
                sources = [CORE / 'Src' / (module + '.c') for module in modules]
                subprocess.run([cc, *flags, f'-I{CORE / "Inc"}', f'-I{TESTS / "mocks"}',
                                *sources, TESTS / f'test_{name}.c'], cwd=tmp, check=True)
                subprocess.run([exe], cwd=tmp, check=True)
    subprocess.run([sys.executable, TESTS / 'test_tools.py'], check=True)


if __name__ == '__main__':
    run()
