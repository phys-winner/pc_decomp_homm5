"""Run the shared policy's topology, threshold, ring-window and QA fixtures."""
import unittest

from test_static_tls import ROOT, compile_probe


class CoreFightTest(unittest.TestCase):
    def test_shared_policy_fixtures(self):
        fixture = (ROOT / 'tests/fixtures/core_fight.c').read_text()
        for edition in ('toe', 'vanilla', 'hof'):
            compile_probe('core_fight_' + edition,
                          '#define PORT_CORES_IMPLEMENTATION\n' + fixture, {},
                          extra_flags=() if edition == 'toe' else ('/DHOMM5_LEGACY_UI',))

    def test_shared_header_is_current(self):
        shared = ROOT.parent / 'launcher/native/cores.h'
        if not shared.is_file():
            self.skipTest('shared launcher checkout is unavailable')
        self.assertEqual((ROOT / 'android/host/port_cores.h').read_text(), shared.read_text())


if __name__ == '__main__':
    unittest.main()
