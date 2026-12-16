"""Essential ProductSet reader, publisher, and collector lifetime races."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time


def run(*args, success=True):
    p = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=30)
    assert (p.returncode == 0) == success, (args, p.returncode, p.stdout, p.stderr)
    return p.stdout + p.stderr


def wait_ready(process, ready):
    deadline = time.monotonic() + 10
    while not ready.exists():
        assert process.poll() is None, process.communicate()
        assert time.monotonic() < deadline, 'probe readiness timeout'
        time.sleep(.01)


def finish(process):
    stdout, stderr = process.communicate(timeout=30)
    assert process.returncode == 0, (process.returncode, stdout, stderr)


def main():
    parser = argparse.ArgumentParser()
    for name in ('generation', 'probe'):
        parser.add_argument('--' + name, required=True)
    args = parser.parse_args()
    processes = []
    with tempfile.TemporaryDirectory(prefix='hs-gen-') as temporary:
        base = Path(temporary)
        root = base / 'build'

        def publish(namespace, version, data):
            run(args.probe, 'publish-action', root, namespace, namespace, version,
                'fixture/product', 'product.bin', data)
            return root / 'Actions' / namespace / 'result.json'

        def compose(scope, result):
            run(args.generation, '--compose', '--build-root', root, '--scope', scope,
                '--result', result)

        def gc(target=root):
            return run(args.generation, '--gc', '--build-root', target)

        def hold(manifest_path, bad=None, mode='hold'):
            serial = len(processes)
            ready, release = base / f'ready{serial}', base / f'release{serial}'
            command = [args.probe, mode, str(manifest_path), str(ready), str(release)]
            if bad:
                command.append(str(bad))
            process = subprocess.Popen(command, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, text=True)
            processes.append(process)
            wait_ready(process, ready)
            return process, release

        def selected_products(scope):
            manifest_path = root / 'Generations/current' / f'{scope}.json'
            manifest = json.loads(manifest_path.read_text())
            return manifest_path, manifest

        try:
            result_a = publish('fixture', '1', 'A')
            compose('test', result_a)
            manifest_path, manifest_a = selected_products('test')
            product_a = root / manifest_a['products'][0]['locator']
            assert manifest_a['products'][0]['locator'] == 'Products/fixture/product.bin'
            assert not (root / 'Products/fixture/.leases').exists()
            assert product_a.read_bytes() == b'A'
            bad = base / 'bad.json'
            bad.write_text('{}')
            reader, release = hold(manifest_path, bad=bad)

            result_b = publish('fixture', '2', 'B')
            compose('test', result_b)
            _, manifest_b = selected_products('test')
            product_b = root / manifest_b['products'][0]['locator']
            assert product_b == product_a and product_b.read_bytes() == b'B'
            release.touch()
            finish(reader)
            gc()
            assert [p.name for p in (root / 'Products/fixture').iterdir()] == ['product.bin']
            run(args.generation, '--verify', '--build-root', root, '--scope', 'test')
            print('PASS single-path ProductSet publish and GC')

            # Separate scopes may select different action Products with the same logical ID.
            result_other = publish('fixture_other', '1', 'C')
            compose('other', result_other)
            _, other_manifest = selected_products('other')
            other_product = root / other_manifest['products'][0]['locator']
            _, current_manifest = selected_products('test')
            current_product = root / current_manifest['products'][0]['locator']
            assert other_manifest['products'][0]['logical_id'] == current_manifest['products'][0]['logical_id']
            assert other_product != current_product and other_product.read_bytes() == b'C'
            run(args.generation, '--verify', '--build-root', root, '--scope', 'other')

            # Producer, compose, and GC must all wait for the root mutation lock.
            producer = [args.probe, 'publish-action', root, 'locked', 'locked', '1',
                        'fixture/product', 'product.bin', 'D']
            run(*producer)
            producer_result = root / 'Actions/locked/result.json'
            compose('locked', producer_result)
            guard, guard_release = hold(root, mode='mutation')
            contenders = []
            commands = [producer,
                [args.generation, '--compose', '--build-root', root, '--scope', 'locked',
                 '--result', producer_result],
                [args.generation, '--gc', '--build-root', root]]
            for command in commands:
                process = subprocess.Popen(list(map(str, command)), stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE, text=True)
                contenders.append(process)
                processes.append(process)
            time.sleep(.4)
            assert all(process.poll() is None for process in contenders), 'mutator bypassed root lock'
            guard_release.touch()
            finish(guard)
            for process in contenders:
                finish(process)
            compose('locked', producer_result)
            run(args.generation, '--verify', '--build-root', root, '--scope', 'locked')
            print('PASS producer, compose, and GC root-lock contention')

            if os.name == 'nt':
                import _winapi
                guarded = base / 'guarded'
                res = run(args.probe, 'publish-action', guarded, 'fixture', 'fixture', '3',
                          'fixture/product', 'product.bin', 'ok')
                compose_args = [args.generation, '--compose', '--build-root', guarded,
                                '--scope', 'guarded', '--result', guarded / 'Actions/fixture/result.json']
                run(*compose_args)
                stale_dir = guarded / ('Products/fixture/' + ('0' * 64))
                stale_dir.mkdir(parents=True)
                selected_manifest = guarded / 'Generations/current/guarded.json'
                manifest_bytes = selected_manifest.read_bytes()
                current_manifest = json.loads(manifest_bytes)
                current_product = guarded / current_manifest['products'][0]['locator']
                current_bytes = current_product.read_bytes()
                outside = base / 'outside'
                outside.mkdir()
                (outside / 'keep').write_bytes(b'untouched')
                junction = stale_dir / 'nested/link'
                junction.parent.mkdir()
                _winapi.CreateJunction(str(outside), str(junction))
                try:
                    run(args.generation, '--gc', '--build-root', guarded, success=False)
                    assert selected_manifest.read_bytes() == manifest_bytes
                    assert current_product.read_bytes() == current_bytes
                    assert (outside / 'keep').read_bytes() == b'untouched'
                finally:
                    if junction.exists():
                        os.rmdir(junction)
                        os.rmdir(junction.parent)
                gc(guarded)
                assert not stale_dir.exists()
                assert current_product.read_bytes() == current_bytes
                assert (outside / 'keep').read_bytes() == b'untouched'
                print('PASS GC refuses unsafe directory, collects after repair')
        finally:
            for process in processes:
                if process.poll() is None:
                    process.kill()
                    process.communicate(timeout=5)


if __name__ == '__main__':
    main()
