#!/usr/bin/env python3
"""Run lpac with its stdio APDU driver wired to freeeuicc_stdio.py.

Usage: run_lpac_stdio.py <lpac binary> <freeeuicc binary> <state dir> -- <lpac args...>
"""
import os
import subprocess
import sys

def main():
    args = sys.argv[1:]
    if '--' not in args:
        print('usage: run_lpac_stdio.py <lpac> <freeeuicc> <state> -- <lpac args...>', file=sys.stderr)
        return 2
    i = args.index('--')
    lpac, euicc, state = args[0], args[1], args[2]
    lpac_args = args[i + 1:]

    # lpac writes JSON requests to its stdout and reads responses from its stdin.
    # wrapper reads JSON requests from its stdin and writes responses to its stdout.
    lpac_in_r, lpac_in_w = os.pipe()
    lpac_out_r, lpac_out_w = os.pipe()

    here = os.path.dirname(os.path.abspath(__file__))
    wrapper_path = os.path.join(here, 'freeeuicc_stdio.py')
    if not os.path.exists(wrapper_path):
        wrapper_path = os.path.join(here, '..', 'bridge', 'freeeuicc_stdio.py')
    wrapper = subprocess.Popen([sys.executable, wrapper_path, '--euicc', euicc, '--state', state],
                               stdin=lpac_out_r, stdout=lpac_in_w, stderr=sys.stderr)
    lpac_proc = subprocess.Popen([lpac] + lpac_args,
                                 stdin=lpac_in_r, stdout=lpac_out_w, stderr=sys.stderr,
                                 env=dict(os.environ, LPAC_APDU='stdio'))
    os.close(lpac_in_r)
    os.close(lpac_in_w)
    os.close(lpac_out_r)
    os.close(lpac_out_w)
    rc = lpac_proc.wait()
    wrapper.terminate()
    wrapper.wait(timeout=2)
    return rc

if __name__ == '__main__':
    sys.exit(main())
