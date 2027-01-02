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
GATEWAY = ['watchdog', 'operating_state', 'maintenance', 'control', 'acc_startup', 'isotp', 'can_queue', 'diagnostics']
CASES = {
    'startup': [],
    'watchdog': ['watchdog'],
    'configuration': ['configuration'],
    'control': ['control'],
    'flash_layout': [],
    'maintenance': ['configuration', 'maintenance', 'operating_state'],
    'transport': ['isotp', 'can_queue', 'diagnostics'],
    'gateway': GATEWAY,
    'stock_acc': GATEWAY,
    'filter': GATEWAY,
    'passthrough': GATEWAY,
    'saturation': GATEWAY,
    'faults': GATEWAY,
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


def build(cc, directory, name, modules, debug, *, reference_acc=False):
    """Build one native executable, never targeting the physical CAN buses."""
    msvc = Path(cc).stem.lower() == 'cl'
    exe = Path(directory) / (name + ('.exe' if os.name == 'nt' else ''))
    flags = (['/nologo', '/std:c11', '/W4', '/WX', '/Od' if debug else '/O2',
              f'/Fe:{exe}'] if msvc else
             ['-std=c11', '-Wall', '-Wextra', '-Werror', '-O0' if debug else '-O2',
              '-o', str(exe)])
    if debug:
        flags.append('-DDEBUG=1')
    if reference_acc:
        flags.extend(['-DCANFILTER_HOST_BUILD', '-DCANFILTER_ACC_REFERENCE'])
    if 'configuration' in modules:
        flags.append('-DCONFIGURATION_HOST_TEST')
    sources = [CORE / 'Src' / (module + '.c') for module in modules]
    subprocess.run([cc, *flags, f'-I{CORE / "Inc"}', f'-I{TESTS / "mocks"}',
                    *sources, TESTS / f'{name}.c'], cwd=directory, check=True)
    return exe


def run():
    cc = compiler()
    with tempfile.TemporaryDirectory(prefix="canfilter-") as tmp:
        for debug in (False, True):
            print('Host debug' if debug else 'Host release', flush=True)
            for name, modules in CASES.items():
                exe = build(cc, tmp, 'test_' + name, modules, debug)
                subprocess.run([exe], cwd=tmp, check=True)
            for reference in (False, True):
                print('Historical ACC reference (host only)' if reference else 'Phase 4 radar profiles', flush=True)
                if reference:
                    for name in ('gateway', 'maintenance'):
                        exe = build(cc, tmp, 'test_' + name, CASES[name], debug, reference_acc=True)
                        subprocess.run([exe], cwd=tmp, check=True)
                exe = build(cc, tmp, 'replay_gateway', GATEWAY, debug, reference_acc=reference)
                args = ['--reference-acc'] if reference else []
                subprocess.run([sys.executable, '-B', TESTS / 'test_replay.py', exe, *args], cwd=tmp, check=True)
    for test in ['test_capture.py', 'test_tools.py', 'test_bench.py', 'test_acc_review.py']:
        subprocess.run([sys.executable, TESTS / test], check=True)


if __name__ == '__main__':
    run()
