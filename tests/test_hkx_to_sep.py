# SPDX-License-Identifier: MIT
"""Test direct conversion with small decoded tracks and an independent SEP1 reader."""

from contextlib import redirect_stdout
import io
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from hkx_to_sep import CENTER, ROOT, convert


def track(x=0):
    return SimpleNamespace(translations=[[x, 0, 0]] * 3, rotations=[[0, 0, 0, 1]] * 3, scales=[[1, 1, 1]] * 3)


def read(path):
    with path.open("rb") as stream:
        magic, count, frames, seconds = struct.unpack("<4sIIf", stream.read(16))
        result = {}
        for _ in range(count):
            length, samples = struct.unpack("<BI", stream.read(5))
            name = stream.read(length).decode()
            result[name] = np.frombuffer(stream.read(28 * samples), "<f4").reshape(samples, 7)
        return (magic, frames, seconds, stream.read()), result


class ConversionTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.first = Path(temp.name) / "first.sep"
        self.second = Path(temp.name) / "second.sep"
        self.skeleton = SimpleNamespace(bones=[ROOT, "Helper", CENTER, "Arm"], parents=[-1, 0, 0, 2])
        self.clip = SimpleNamespace(original_skeleton_name=ROOT, num_frames=3, duration=.75, blend_hint=0,
                                    track_to_bone_indices=[], tracks=[track(), track(), track(2), track(5)])
        quiet = redirect_stdout(io.StringIO())
        quiet.__enter__()
        self.addCleanup(quiet.__exit__, None, None, None)

    def test_root_composition_and_timing(self):
        # A sharp middle key and unequal endpoints must survive unchanged.
        root = self.clip.tracks[0]
        root.translations = [[0, 0, 0], [1, 2, 3], [3, 4, 5]]
        root.rotations[1] = [0, 0, 1, 1]
        convert(self.clip, self.skeleton, [self.first])
        header, bones = read(self.first)
        self.assertEqual(header, (b"SEP1", 3, .75, b""))
        self.assertEqual(set(bones), {CENTER, "Arm"})
        np.testing.assert_allclose(bones[CENTER][:, :3], [[2, 0, 0], [1, 4, 3], [5, 4, 5]])
        np.testing.assert_allclose(bones[CENTER][1, 3:], [0, 0, np.sqrt(.5), np.sqrt(.5)])
        np.testing.assert_array_equal(bones["Arm"], [[5, 0, 0, 0, 0, 0, 1]])

    def test_partial_binding(self):
        self.clip.track_to_bone_indices = [3, 2]
        self.clip.tracks = [track(6), track(9)]
        convert(self.clip, self.skeleton, [self.first])
        _, bones = read(self.first)
        self.assertEqual(bones["Arm"][0, 0], 6)
        self.assertEqual(bones[CENTER][0, 0], 9)

    def test_bad_bindings(self):
        self.clip.tracks = [track(), track()]
        for indices in ([], [1], [2, 2], [-1, 3], [3, 4], [0, 1]):
            with self.subTest(indices=indices), self.assertRaises(ValueError):
                self.clip.track_to_bone_indices = indices
                convert(self.clip, self.skeleton, [self.first])
        self.assertFalse(self.first.exists())

    def pair(self):
        self.clip.original_skeleton_name = "PairedRoot"
        self.clip.bone_names = ["2_", "2_" + CENTER, CENTER, ROOT, "2_" + ROOT]
        self.clip.tracks = [track(80), track(7), track(4), track(1), track(2)]

    def test_pair_uses_named_roles_without_static_placement(self):
        self.pair()
        convert(self.clip, self.skeleton, [self.first, self.second])
        first, a = read(self.first)
        second, b = read(self.second)
        self.assertEqual(first, second)
        self.assertEqual(a[CENTER][0, 0], 5)
        self.assertEqual(b[CENTER][0, 0], 9)

    def test_unsupported_pose_data(self):
        self.clip.blend_hint = 1
        with self.assertRaisesRegex(ValueError, "Additive"):
            convert(self.clip, self.skeleton, [self.first])
        self.clip.blend_hint = 0
        self.pair()
        self.clip.tracks[0].translations[1] = [0, 0, 0]
        with self.assertRaisesRegex(ValueError, "Animated placement"):
            convert(self.clip, self.skeleton, [self.first, self.second])
        cases = (
            ("scales", [2, 1, 1], "SEP1 cannot represent non-unit scale"),
            ("scales", [np.nan, 1, 1], "Non-finite transform samples"),
            ("translations", [1, np.nan, 3], "Non-finite transform samples"),
            ("rotations", [0] * 4, "Invalid rotation samples"),
        )
        for field, value, message in cases:
            self.pair()
            getattr(self.clip.tracks[1], field)[1] = value
            with self.subTest(field=field, value=value), self.assertRaisesRegex(
                ValueError, rf"Cannot convert second\.sep: {message} on NPC COM"
            ):
                convert(self.clip, self.skeleton, [self.first, self.second])
            self.assertFalse(self.first.exists())
            self.assertFalse(self.second.exists())

    def test_do_not_overwrite_or_leave_half_a_pair(self):
        self.pair()
        self.second.write_bytes(b"keep")
        for outputs in ([self.first], [self.first, self.first], [self.first, self.second]):
            with self.subTest(outputs=outputs), self.assertRaises(ValueError):
                convert(self.clip, self.skeleton, outputs)
        self.assertFalse(self.first.exists())
        self.assertEqual(self.second.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()
