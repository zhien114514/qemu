#!/usr/bin/env python3
"""Install-tree helper with a Windows copy fallback (see _dbg notes below).

Upstream creates symlinks in build/qemu-bundle for the install tree. On
Windows without SeCreateSymbolicLinkPrivilege / Developer Mode, absolute-
target symlinks fail (WinError 1314); this local variant copies instead,
which is functionally equivalent for builds that never consume the bundle.
"""

from pathlib import PurePath
import errno
import json
import os
import shlex
import subprocess
import sys
import traceback

def _dbg(msg):
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                               'symlink-install-tree.debug.log'), 'a') as f:
            f.write(msg + '\n')
    except OSError:
        pass

def destdir_join(d1: str, d2: str) -> str:
    if not d1:
        return d2
    # c:\destdir + c:\prefix must produce c:\destdir\prefix
    return str(PurePath(d1, *PurePath(d2).parts[1:]))

def main():
    introspect = os.environ.get('MESONINTROSPECT')
    out = subprocess.run([*shlex.split(introspect), '--installed'],
                         stdout=subprocess.PIPE, check=True).stdout
    _dbg('introspect ok, %d bytes' % len(out))
    for source, dest in json.loads(out).items():
        bundle_dest = destdir_join('qemu-bundle', dest)
        path = os.path.dirname(bundle_dest)
        try:
            os.makedirs(path, exist_ok=True)
        except BaseException as e:
            print(f'error making directory {path}', file=sys.stderr)
            raise e
        try:
            os.symlink(source, bundle_dest)
        except OSError as e:
            if e.errno == errno.EEXIST:
                # Upstream semantics: an existing entry is acceptable.
                pass
            else:
                # Windows privilege issues (e.g. WinError 1314): copy instead.
                # Sources that do not exist yet (build artifacts produced
                # later, e.g. build/trace/*) are skipped: symlinks may dangle,
                # copies cannot, and this bundle tree is only consumed by
                # `ninja install`-style targets which this build never runs.
                import shutil
                if not os.path.exists(source):
                    pass
                else:
                    if os.path.lexists(bundle_dest):
                        os.remove(bundle_dest)
                    if os.path.isdir(source):
                        shutil.copytree(source, bundle_dest, dirs_exist_ok=True)
                    else:
                        shutil.copyfile(source, bundle_dest)
        except BaseException as e:
            if not isinstance(e, OSError) or e.errno != errno.EEXIST:
                if os.name == 'nt':
                    print('Please enable Developer Mode to support soft link '
                          'without Administrator permission')
                print(f'error making symbolic link {dest}', file=sys.stderr)
                raise e

_dbg('--- run --- MESONINTROSPECT=' + repr(os.environ.get('MESONINTROSPECT')))
try:
    main()
    _dbg('run ok')
except BaseException as e:
    _dbg('FAILED: ' + ''.join(traceback.format_exception(e)))
    raise
