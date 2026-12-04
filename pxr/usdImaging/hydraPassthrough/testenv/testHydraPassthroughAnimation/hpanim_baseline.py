#!/usr/bin/env python
#
# FROZEN. Part of the animation test harness; see HARNESS.md.
#
# Captures baseline/<asset>.json: the base render snapshot (welded) of
# every generated asset from the *pre-change* build. Run once, before any
# implementation work, against 6db79e320:
#
#   python hpanim_baseline.py
#
# Refuses to overwrite existing baseline files unless --force is given.

import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import hpanim_adapter as adapter  # noqa: E402
from hpanim_checks import find_assets  # noqa: E402
from hpanim_snapshot import snapshot, snapshot_to_json  # noqa: E402


def main(argv):
    force = '--force' in argv
    out_dir = os.path.join(HERE, 'baseline')
    os.makedirs(out_dir, exist_ok=True)
    assets, _ = find_assets(HERE)
    for asset in assets:
        if asset.external:
            continue
        path = os.path.join(out_dir, asset.name + '.json')
        if os.path.exists(path) and not force:
            print('exists, skipping', path)
            continue
        rd = adapter.render_base(asset.stage(), asset.refine, 'welded')
        data = snapshot_to_json(snapshot(rd))
        with open(path, 'w') as f:
            json.dump(data, f, indent=1, sort_keys=True)
            f.write('\n')
        print('wrote', os.path.basename(path))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
