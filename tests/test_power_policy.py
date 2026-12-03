import importlib.util
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

MODULE = Path(__file__).resolve().parents[1] / "modules/appliance/power-policy.py"
SPEC = importlib.util.spec_from_file_location("power_policy", MODULE)
policy = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(policy)


class FrequencyPolicyTests(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        self.cpu = root / "cpu"
        self.devfreq = root / "devfreq"
        self.state = root / "limits.json"
        self.cpu_limit = self.fixture(self.cpu / "policy0", "scaling_", 408000, 1800000,
                                      "408000 600000 816000 1104000 1416000 1800000")
        self.gpu_limit = self.fixture(self.devfreq / "fde60000.gpu", "", 200000000, 800000000,
                                      "800000000 600000000 400000000 300000000 200000000")
        self.dmc_limit = self.fixture(self.devfreq / "dmc", "", 324000000, 1056000000,
                                      "324000000 528000000 780000000 1056000000")

    @staticmethod
    def fixture(root, prefix, minimum, maximum, table):
        root.mkdir(parents=True)
        for name, value in (("min_freq", minimum), ("max_freq", maximum), ("available_frequencies", table)):
            (root / (prefix + name)).write_text(str(value))
        return root / (prefix + "max_freq")

    def apply(self, enabled):
        return policy.configure(enabled, self.cpu, self.devfreq, self.state)

    def test_repeat_and_restore_original_bounds(self):
        self.assertEqual(self.apply(True), {"cpu:policy0": 1104000, "gpu:fde60000.gpu": 400000000})
        self.apply(True)
        self.assertEqual(self.dmc_limit.read_text(), "1056000000")
        self.assertEqual(self.apply(False), {"cpu:policy0": 1800000, "gpu:fde60000.gpu": 800000000})
        self.assertFalse(self.state.exists())

    def test_existing_lower_limit_is_preserved(self):
        self.cpu_limit.write_text("816000")
        self.assertEqual(self.apply(True)["cpu:policy0"], 816000)
        self.assertEqual(self.apply(False)["cpu:policy0"], 816000)

    def test_failed_gpu_write_rolls_back_cpu(self):
        set_limit = policy.set_limit

        def rejected(path, value):
            if path == self.gpu_limit and value == 400000000:
                raise OSError("rejected GPU setting")
            set_limit(path, value)

        with patch.object(policy, "set_limit", side_effect=rejected):
            with self.assertRaises(OSError):
                self.apply(True)
        self.assertEqual(int(self.cpu_limit.read_text()), 1800000)
        self.apply(False)
        self.assertFalse(self.state.exists())


if __name__ == "__main__":
    unittest.main()
