#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Convert locally installed Skyrim SE solo animations for the vanilla catalogue."""

import argparse
from copy import deepcopy
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory

import numpy as np

from prepare_vanilla_pairs import CHARACTER, ROOT, SKELETON, convert_role, read_assets


ANIMATIONS = {
    "sit-cross-legged-enter": "idlesit_crosslegged_enter",
    "sit-cross-legged": "idlesit_crosslegged",
    "pray-crouched-enter": "idlepraycrouched_enter",
    "pray-crouched": "idlepraycrouched_loop",
    "stand-proud": "wall_soldier_idlehandsonhipsloop",
    "stand-proud-arms-crossed": "wall_soldier_idlearmscrossedloop",
    "nocturnal-rise": "nocturnalrisingpool_enter",
    "nocturnal-descend": "nocturnalrisingpool_exit",
    "nocturnal-idle-a": "nocturnalrisingpool_idle01",
    "nocturnal-idle-b": "nocturnalrisingpool_idle02",
    "nocturnal-look-left": "nocturnalrisingpool_idle07",
    "nocturnal-look-right": "nocturnalrisingpool_idle06",
}
OUTPUT = Path("SKSE/Plugins/SkyEmote/Clips/vanilla")


def bind_tracks(clip, skeleton):
    indices = clip.track_to_bone_indices or list(range(len(clip.tracks)))
    if (clip.original_skeleton_name != ROOT or clip.blend_hint or clip.num_frames < 2
            or not np.isfinite(clip.duration) or clip.duration <= 0
            or sorted(indices) != list(range(len(skeleton.bones))) or len(indices) != len(clip.tracks)):
        raise ValueError("Expected an absolute Skyrim character clip with a full skeleton binding.")
    clip.bone_names = [skeleton.bones[index] for index in indices]
    root = clip.tracks[clip.bone_names.index(ROOT)]
    if not np.allclose(root.translations, 0, atol=.001) or not np.allclose(
            np.abs(np.asarray(root.rotations)), (0, 0, 0, 1), atol=.001):
        raise ValueError("Unexpected motion on the actor root.")
    return clip


def lower_pose(rise):
    # Nocturnal's native sleep state holds the first sample of the rise.
    pose = deepcopy(rise)
    pose.num_frames = 2
    pose.duration = 1 / 30
    for track in pose.tracks:
        track.translations = [track.translations[0]] * 2
        track.rotations = [track.rotations[0]] * 2
        track.scales = [track.scales[0]] * 2
    return pose


def prepare(archive, output, decoder):
    if output.is_relative_to(Path(__file__).resolve().parents[1]):
        raise ValueError("Choose a local output directory outside the SkyEmote source checkout.")
    sys.path.insert(0, str(decoder))
    from anim_skyrim import load_skyrim_animation, load_skyrim_skeleton

    paths = {name: CHARACTER + "animations/" + asset + ".hkx" for name, asset in ANIMATIONS.items()}
    assets = read_assets(archive, {SKELETON, *paths.values()})
    with TemporaryDirectory(prefix="skyemote-vanilla-solo-") as temp:
        file = Path(temp, "clip.hkx")
        file.write_bytes(assets[SKELETON])
        skeleton = load_skyrim_skeleton(file)
        if not skeleton:
            raise ValueError("Could not read the vanilla Skyrim skeleton.")
        clips = {}
        for name, path in paths.items():
            file.write_bytes(assets[path])
            clips[name] = bind_tracks(load_skyrim_animation(file), skeleton)

    clips["nocturnal-lowered"] = lower_pose(clips["nocturnal-rise"])
    encoded = {name: convert_role(clip, skeleton, "") for name, clip in clips.items()}
    directory = output / OUTPUT
    directory.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".vanilla-solo-", dir=directory) as temp:
        for name, data in encoded.items():
            file = Path(temp, name + ".sep")
            file.write_bytes(data)
            file.replace(directory / file.name)
    print(f"Wrote {len(encoded)} local pose clips to {directory}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, required=True, help="Skyrim - Animations.bsa")
    parser.add_argument("--decoder", type=Path, required=True, help="PyNifly HKX directory containing anim_skyrim.py")
    parser.add_argument("--output", type=Path, required=True, help="Local staging directory outside the source checkout")
    args = parser.parse_args()
    try:
        prepare(args.archive, args.output.resolve(), args.decoder.resolve())
    except (AttributeError, ImportError, OSError, ValueError, KeyError, IndexError, struct.error) as error:
        parser.exit(1, f"{error}\n")
