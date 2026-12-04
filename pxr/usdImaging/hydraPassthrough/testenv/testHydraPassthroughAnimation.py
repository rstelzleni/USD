#!/pxrpythonsubst
#
# FROZEN. Entry point for the animation test harness; see
# testHydraPassthroughAnimation/HARNESS.md.
#
#   testHydraPassthroughAnimation --stage N [--only a,b] [--dir DIR]
#
# Registered with ctest once per stage gate
# (testHydraPassthroughAnimation_stage0/1/2). The harness directory is
# found via --dir, $HDPT_ANIM_HARNESS_DIR, or the current directory (ctest
# runs the test in a copy of the installed test dir).

import argparse
import os
import sys


def harness_dir(arg):
    candidates = [arg, os.environ.get('HDPT_ANIM_HARNESS_DIR'), os.getcwd(),
                  os.path.join(os.getcwd(), 'testHydraPassthroughAnimation')]
    for c in candidates:
        if c and os.path.exists(os.path.join(c, 'hpanim_checks.py')):
            return os.path.abspath(c)
    raise SystemExit('animation harness directory not found')


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--stage', type=int, required=True, choices=(0, 1, 2))
    p.add_argument('--only', default='')
    p.add_argument('--dir', default=None)
    args = p.parse_args()
    d = harness_dir(args.dir)
    sys.path.insert(0, d)
    import hpanim_checks
    only = [x for x in args.only.split(',') if x]
    return hpanim_checks.Harness(args.stage, d, only or None).run()


if __name__ == '__main__':
    sys.exit(main())
