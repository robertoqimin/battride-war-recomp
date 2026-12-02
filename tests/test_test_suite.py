"""What scripts/perf/test_suite.py reads and decides (no game)."""
import argparse
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts/perf'))
import test_suite as t  # noqa: E402

LOG = '''[ppu-native] check func_004B5120: 1000000 calls, 0 mismatches
[ppu-native] lookup: 1000000 calls, 75 at the head, 999087 cache hits
[ppu-native] check func_004B5120: 2000000 calls, 0 mismatches
[ppu-native] vector leaf: 500000 calls, 11 stores, 0 mismatches
[ppu-native] palette: 20000 loops, 155025 bones, 0 mismatches
[ppu-native] pair test: 3000000 calls, 0 mismatches, 12 passed on; rejected: null 0
open data/stg/STG19/a data/stg/STG04/b data/stg/STG04/c
'''


class Reading(unittest.TestCase):
    def test_the_last_count_of_each_kind(self):
        c = t.check_counts(LOG)
        self.assertEqual(c['func_004B5120'], (2000000, 0))
        self.assertEqual(c['vector leaf'], (500000, 0))
        self.assertEqual(c['palette'], (20000, 0))
        self.assertEqual(c['pair test'], (3000000, 0))

    def test_verdicts_of_a_checked_run(self):
        self.assertEqual(t.check_result(LOG)['verdict'], 'ok')
        self.assertEqual(t.check_result(LOG + '[ppu-native] MISMATCH palette: registers\n')['verdict'], 'DIFFERS')
        self.assertEqual(t.check_result(LOG.replace('11 stores, 0', '11 stores, 3'))['verdict'], 'DIFFERS')
        self.assertEqual(t.check_result('nothing')['verdict'], 'nothing checked')
        self.assertEqual(t.check_result(LOG, 'crashed')['verdict'], 'CRASHED')
        self.assertEqual(t.check_result(LOG, 'window closed')['verdict'], 'redo (window closed)')
        # a difference is reported however the run ended
        self.assertEqual(t.check_result(LOG + 'MISMATCH', 'window closed')['verdict'], 'DIFFERS')

    def test_how_a_run_ended(self):
        self.assertEqual(t.how_it_ended(LOG, True), 'ok')
        self.assertEqual(t.how_it_ended(LOG + '[RSX vulkan] window closed, exiting\n', False), 'window closed')
        self.assertEqual(t.how_it_ended(LOG, False), 'crashed')

    def test_the_stage_is_the_one_with_most_files(self):
        self.assertEqual(t.stages_of(LOG), ['STG04', 'STG19'])
        self.assertEqual(t.stages_of(''), [])


    def test_offline_verdicts(self):
        self.assertEqual(t.offline_verdict(0, 'palette: 200895 bones, 47257 skipped, all as lifted\n'), 'ok')
        self.assertEqual(t.offline_verdict(0, 'pair test: skipped (no generated sources)\n'), 'skipped')
        self.assertEqual(t.offline_verdict(1, 'pair test: skipped (x)'), 'FAILED')
        self.assertEqual(t.offline_verdict(0, ''), 'ok')


class Deciding(unittest.TestCase):
    def test_compare(self):
        # measured on 2026-11-29
        self.assertEqual(t.compare([46.0, 46.6, 45.8, 46.0, 45.8], [50.2, 50.4, 50.8, 50.6, 50.2])[0], 'better')
        self.assertEqual(t.compare([45.4, 45.8, 45.4, 45.0, 45.2], [46.4, 45.8, 46.0, 46.2, 46.2])[0], 'mostly better')
        self.assertEqual(t.compare([48.0, 49.1, 52.0], [52.2, 51.1, 47.7])[0], 'tie')
        self.assertEqual(t.compare([50, 51, 52], [40, 41, 42])[0], 'worse')
        self.assertEqual(t.compare([46, 46, 46, 46, 46], [45, 45, 45, 45, 47])[0], 'mostly worse')
        self.assertEqual(t.compare([50, 51], [60, 61])[0], 'too few runs')

    def test_options(self):
        self.assertEqual(t.parse_missions('1-3,7'), [1, 2, 3, 7])
        name, binary, env = t.parse_variant('vec=/bin/true,PORT_A=1,PORT_B=0')
        self.assertEqual((name, env), ('vec', ['PORT_A=1', 'PORT_B=0']))
        for bad in ('vec', '=x', 'vec=/bin/true,PORT_A'):
            with self.assertRaises(argparse.ArgumentTypeError):
                t.parse_variant(bad)

    def test_ab_interleaves_and_pairs(self):
        calls = []
        worst = {'base': 42.0, 'new': 45.0}

        def fake(tree, binary, out, seconds, env, tutorial):
            name = out.name[:-1]
            calls.append(out.name)
            if out.name == 'new3':
                return None                     # a run that failed leaves its pair out
            return {'worst5_fps': worst[name], 'avg_fps': 50.0, 'p99_ms': 25.0, 'busy_ms': 18.0, 'frames': 3000, 'draws': {'mean': 650}}
        with mock.patch.object(t, 'bench', fake):
            rows = t.run_ab([('base', Path('/a'), []), ('new', Path('/b'), [])], Path('/out'), 5, 60, Path('/x'), lambda s: None)
        self.assertEqual(calls[:4], ['base1', 'new1', 'new2', 'base2'])
        self.assertEqual(sorted(calls), sorted('%s%d' % (n, i) for n in worst for i in range(1, 6)))
        self.assertEqual(rows[1]['verdict'], 'better')
        self.assertEqual(rows[1]['gain'], 3.0)
        self.assertEqual(rows[1]['runs'], 4)

    def test_no_variant_keeps_its_place(self):
        for n in (2, 3, 4):
            v = list('abcd'[:n])
            orders = [t.round_order(v, i) for i in range(1, 2 * n + 1)]
            for o in orders:
                self.assertEqual(sorted(o), v)
            for name in v:
                self.assertGreater(len({o.index(name) for o in orders}), 1)
            firsts = [o[0] for o in orders]
            self.assertTrue(all(firsts.count(x) == 2 for x in v))

    def test_report(self):
        good = {'offline': {'a.sh': {'verdict': 'ok', 'seconds': 1, 'last': ''}},
                'stages': {'x mission 1': dict(t.check_result(LOG), stage='STG04')}}
        self.assertIn('**Everything passed.**', t.report(good))
        self.assertIn('| x mission 1 | STG04 | ok |', t.report(good))
        bad = json.loads(json.dumps(good))
        bad['offline']['a.sh']['verdict'] = 'FAILED'
        bad['stopped'] = 'ninja is running'
        text = t.report(bad)
        self.assertNotIn('Everything passed', text)
        self.assertIn('stopped early: ninja is running', text)
        self.assertIn('a.sh failed', text)

    def test_a_kept_stage_is_not_played_again(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            d = out / 'tree/m1'
            d.mkdir(parents=True)
            (d / 'result.json').write_text(json.dumps({'verdict': 'ok', 'stage': 'STG04', 'counts': {}}))
            with mock.patch.object(t, 'ready', side_effect=AssertionError('started a game')):
                r = t.run_stages([Path('/x/tree')], out, Path('/s'), [1], 1, Path('/none'), lambda s: None)
            self.assertEqual(r['tree mission 1']['stage'], 'STG04')

    def test_a_paused_fight_does_not_count(self):
        line = '[fstat] flips=30 avg=1KiB/frame peak=1KiB draws=%d/frame peak=1\n'
        menu = line % 68 * 20
        fight = ''.join(line % (400 + i * 7 % 50) for i in range(40))
        self.assertEqual(t.paused_share(menu), 0.0)            # menus are not a fight
        self.assertEqual(t.paused_share(menu + fight), 0.0)
        self.assertGreater(t.paused_share(menu + line % 911 * 40), 0.9)
        self.assertGreater(t.paused_share(menu + fight + line % 511 * 60), 0.4)
        self.assertLess(t.paused_share(menu + fight + line % 511 * 8 + fight), 0.2)
        self.assertTrue(t.frozen([1, 5, 5, 5, 5]))
        self.assertFalse(t.frozen([5, 5, 5]))

    def test_what_a_dump_holds_against_the_tables(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree, dump = Path(tmp) / 'tree', Path(tmp) / 'dump'
            (tree / 'port/graphics').mkdir(parents=True)
            (tree / 'src/native').mkdir(parents=True)
            dump.mkdir()
            (tree / 'port/graphics/rsx_engine_bridge.c').write_text('    { 0x00000000000000a1ull, "copy", "x" },\n    if (h == 0x00000000000000ffull) {}\n')
            (tree / 'src/native/rsx_native_programs.inc').write_text('    { 0x00000000000000a2ull, "scene",\n')
            (tree / 'src/native/rsx_native_vertex_programs.inc').write_text('    { 0x00000000000000b1ull, "vp",\n')
            for i, (fp, vp) in enumerate((('a1', 'b1'), ('a2', 'b1'), ('a3', 'b2'), ('ff', '0'))):
                (dump / ('pipe%d.fp.txt' % i)).write_text('location 0\nfp %s\nvp %s\n' % (fp.rjust(16, '0'), vp.rjust(16, '0')))
            r = t.shaders_result(dump, tree)
            self.assertEqual(r['verdict'], 'ok')
            self.assertEqual(r['programs'], [4, 2])
            self.assertEqual(r['new'], [['00000000000000a3', '00000000000000ff'], ['00000000000000b2']])
            self.assertEqual(t.shaders_result(dump, tree, 'window closed')['verdict'], 'redo (window closed)')
            self.assertEqual(t.shaders_result(Path(tmp) / 'none', tree)['verdict'], 'nothing dumped')
            results = {'shaders': {'n mission 1': dict(r, stage='STG04')}}
            self.assertEqual(t.missing_programs(results)['vp 00000000000000b2'], ['n mission 1 (STG04)'])
            text = t.report(results)
            self.assertIn('Everything passed', text)
            self.assertIn('| 00000000000000a3 | n mission 1 (STG04) |', text)

    def test_native_counts(self):
        line = '[native-shaders] 20000 draws: vertex %d native; pixel %d native, %d by translation%s\n'
        good = '[native-shaders] on: 52 programs\n' + line % (20000, 20000, 0, '')
        self.assertEqual(t.native_result(good * 2)['verdict'], 'ok')
        self.assertEqual(t.native_result(good * 2)['draws'], 40000)
        some = t.native_result(good + line % (19990, 19995, 5, ' (00000000000000a3 4; 00000000000000a4 1)') * 2)
        self.assertEqual(some['verdict'], 'partly translated')
        self.assertEqual((some['translated'], some['vertex_translated']), (10, 20))
        self.assertEqual(some['programs'], {'00000000000000a3': 8, '00000000000000a4': 2})
        cut = line % (19990, 19995, 5, ' (00000000000000a3 4; 00000000000000a4 1[cellSpurs] _SendSignal(taskset=0x0079C200 id=0)')
        self.assertEqual(t.native_result(cut)['programs'], {'00000000000000a3': 4, '00000000000000a4': 1})
        self.assertEqual(t.native_result('')['verdict'], 'nothing counted')
        self.assertEqual(t.native_result(good, 'crashed')['verdict'], 'CRASHED')
        self.assertEqual(t.native_result(good + "[native-draw] the shader for 'x' did not build:")['verdict'], 'SHADER FAILED TO BUILD')
        self.assertIn('native: x mission 1: partly translated', t.report({'native': {'x mission 1': dict(some, stage='STG04')}}))

    def test_a_menu_that_animates_a_little_is_still_a_pause(self):
        self.assertTrue(t.frozen([600, 154, 155, 155, 154]))
        self.assertTrue(t.frozen([300, 300, 300, 300]))
        self.assertFalse(t.frozen([181, 181, 194, 193]))
        self.assertFalse(t.frozen([126, 125, 124, 126]))     # a quiet fight
        self.assertFalse(t.frozen([154, 155, 155]))
        stuck = ''.join('[fstat] flips=30 x draws=%d/frame\n' % d for d in [5, 600, 590] + [154, 155] * 20)
        self.assertGreater(t.paused_share(stuck), 0.4)

    def test_native_collects_what_is_missing(self):
        log = ('[native-shaders] 20000 draws: vertex 19874 native; pixel 19874 native, 126 by translation (00000000000000a3 126)\n'
               '[native-shaders] vertex by translation: 00000000000000b2 126\n')
        self.assertEqual(t.native_result(log)['programs'], {'00000000000000a3': 126, 'vp 00000000000000b2': 126})
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / 'dump').mkdir()
            (d / 'dump/pipe7.fp.txt').write_text('location 0\nfp 00000000000000a3\nvp 00000000000000b1\n')
            with mock.patch.object(t, 'table_programs', return_value=(set(), {'00000000000000b1'})):
                r = t.mission_result('native', d, d, log, 'ok')
            self.assertEqual(r['collected'], [['00000000000000a3'], []])
            self.assertIn('RSX_ENGINE_SHADER_DUMP=%s' % (d / 'dump'), t.mission_env('native', d))

    def test_native_programs_drawn(self):
        log = ('[native-shaders] first draw: pixel 00000000000000a3\n[native-shaders] first draw: vertex 00000000000000b1\n'
               '[native-shaders] pixel by program: 00000000000000a3 7; 00000000000000a4 12\n'
               '[native-shaders] vertex by program: 00000000000000b1 19\n'
               '[native-shaders] pixel by program: 00000000000000a3 2\n'
               '[native-shaders] first draw: pixel 00000000000000a5\n'
               '[native-shaders] 20000 draws: vertex 20000 native; pixel 20000 native, 0 by translation\n')
        r = t.native_result(log)
        self.assertEqual(r['verdict'], 'ok')
        self.assertEqual(r['used'], {'pixel': {'00000000000000a3': 9, '00000000000000a4': 12, '00000000000000a5': 0},
                                     'vertex': {'00000000000000b1': 19}})
        results = {'native': {'x mission 1': dict(r, stage='STG04'), 'x mission 2': dict(r, stage='STG05')}}
        self.assertEqual(t.used_programs(results)[:2], [(('pixel', '00000000000000a5'), (0, 2)), (('pixel', '00000000000000a3'), (18, 2))])
        self.assertIn('| pixel 00000000000000a3 | 18 | 2 |', t.report(results))
        self.assertEqual(t.used_programs({'native': {'old': {'draws': 1}}}), [])

    def test_what_each_mission_sets(self):
        d = Path('/out/m1')
        self.assertEqual(t.mission_env('stages', d), ['PORT_PPU_NATIVE=check'])
        self.assertIn('RSX_ENGINE_SHADER_DUMP=/out/m1/dump', t.mission_env('shaders', d))
        self.assertIn('PORT_NATIVE_SHADERS=0', t.mission_env('shaders', d))
        self.assertIn('PORT_NATIVE_SHADERS=1', t.mission_env('native', d))

    def test_refuses_beside_another_game_or_build(self):
        with mock.patch.object(t, 'busy_with', return_value='ninja (pid 1)'), mock.patch.object(t.time, 'sleep'):
            with self.assertRaises(t.Stop):
                t.ready()
        with mock.patch.object(t, 'busy_with', return_value=None), mock.patch.object(t, 'free_mb', return_value=100):
            with self.assertRaises(t.Stop):
                t.ready()


if __name__ == '__main__':
    unittest.main()
