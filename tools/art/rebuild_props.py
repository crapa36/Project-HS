"""Rebuild environment prop sources, then apply every post-process in its fixed order.

  python tools/art/rebuild_props.py --blender <blender.exe> --scan-cache <ph_cache_dir> <generator> [family ...]

<generator> runs all of its stages first:
  environment       create_environment_blender.py with the named families (tree grass rock)
  ground-detail     create_ground_detail_blender.py geometry, finish, verify, register (--revision v001|v002)
  meadow-props      create_meadow_props_blender.py geometry, finish, verify, register
  meadow-additions  create_meadow_additions_blender.py geometry, finish, verify, register
  post              no generator; rerun the post-processes only (post rock after rocks
                    were rewritten elsewhere, e.g. by bake_environment_blender.py)
Then the post-processes run in this order: props/refine_ground_props.py,
create_field_details.py (boulder facets only when the families include rock),
props/remap_wood_grain.py, upgrade_ground_detail_atlases.py. Each is idempotent, so the
chain can follow any generator. Blender previews land under Build/art/ for review.
"""
import argparse
import subprocess
import sys
from pathlib import Path

ART = Path(__file__).resolve().parent
ROOT = ART.parents[1]
STAGES = ('geometry', 'finish', 'verify', 'register')
GENERATORS = {
    'environment': ('create_environment_blender.py', None),
    'ground-detail': ('create_ground_detail_blender.py', STAGES),
    'meadow-props': ('create_meadow_props_blender.py', STAGES),
    'meadow-additions': ('create_meadow_additions_blender.py', STAGES),
    'post': (None, None),
}
FAMILIES = {'environment': {'tree', 'grass', 'rock'}, 'post': {'rock'}}
# The lantern joins the waypost before wood grain maps its planks; the scan stamps
# go last onto the atlases that ground-detail and meadow-additions regenerate.
ATLAS_POST = 'upgrade_ground_detail_atlases.py'


def commands(blender, scan_cache, generator, families, revision):
    def blender_script(script, *args):
        return [blender, '--background', '--factory-startup', '--python', str(ART / script), '--', *args]

    script, stages = GENERATORS[generator]
    if generator == 'environment':
        steps = [blender_script(script, *families)]
    elif stages:
        extra = ('--revision', revision) if generator == 'ground-detail' else ()
        steps = [blender_script(script, '--root', str(ROOT), '--stage', stage, *extra) for stage in stages]
    else:
        steps = []
    field_details = ['rock'] if 'rock' in families else []
    steps += [[sys.executable, str(ART / 'props/refine_ground_props.py')],
              [sys.executable, str(ART / 'create_field_details.py'), *field_details],
              [sys.executable, str(ART / 'props/remap_wood_grain.py')]]
    steps.append(blender_script(ATLAS_POST, str(scan_cache)))
    return steps


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--blender', type=Path, required=True)
    parser.add_argument('--scan-cache', type=Path, required=True, help='Poly Haven 2K cache laid out as in scan_sources.json')
    parser.add_argument('--revision', choices=('v001', 'v002'), default='v001')
    parser.add_argument('generator', choices=tuple(GENERATORS))
    parser.add_argument('families', nargs='*')
    args = parser.parse_args()
    allowed = FAMILIES.get(args.generator, set())
    if not set(args.families) <= allowed or (args.generator == 'environment' and not args.families):
        parser.error(f'{args.generator} takes families from {sorted(allowed)}; environment needs at least one')
    for step in commands(str(args.blender), args.scan_cache.resolve(), args.generator, args.families, args.revision):
        print('>', subprocess.list2cmdline(step), flush=True)
        subprocess.run(step, cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
