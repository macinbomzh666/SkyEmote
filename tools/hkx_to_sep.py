#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Convert one absolute Skyrim HKX to SEP1, or split a named PairedRoot animation."""

import argparse
from pathlib import Path
import struct
import sys

import numpy as np


ROOT = "NPC Root [Root]"
CENTER = "NPC COM [COM ]"


def pose_bones(skeleton):
    # Match DirectPose's parent-before-child walk. Skyrim controls the rest of the rig.
    bones = skeleton.bones
    if len(set(bones)) != len(bones) or ROOT not in bones or CENTER not in bones:
        raise ValueError("Expected a Skyrim character skeleton with unique bone names.")
    center = bones.index(CENTER)
    if len(skeleton.parents) != len(bones) or skeleton.parents[center] != bones.index(ROOT):
        raise ValueError("Expected NPC COM to be a direct child of NPC Root.")
    included = set()
    for index, parent in enumerate(skeleton.parents):
        if not -1 <= parent < index:
            raise ValueError(f"Invalid parent for {bones[index]}.")
        if index == center or parent in included:
            included.add(index)
            yield bones[index]


def samples(name, track, frames):
    xyz = np.asarray(track.translations, dtype=np.float64)
    quat = np.asarray(track.rotations, dtype=np.float64)
    scale = np.asarray(track.scales, dtype=np.float64)
    if xyz.shape != (frames, 3) or quat.shape != (frames, 4) or scale.shape != (frames, 3):
        raise ValueError(f"Unexpected sample count or dimensions for {name}.")
    if not all(np.isfinite(values).all() for values in (xyz, quat, scale)):
        raise ValueError(f"Non-finite transform samples on {name}.")
    if not np.allclose(scale, 1, atol=.001, rtol=0):
        raise ValueError(f"SEP1 cannot represent non-unit scale on {name}.")
    norms = np.linalg.norm(quat, axis=1, keepdims=True)
    if not np.isfinite(norms).all() or (norms < 1e-7).any():
        raise ValueError(f"Invalid rotation samples on {name}.")
    return xyz, quat / norms


def compose_rotation(a, b):
    av, bv = a[:, :3], b[:, :3]
    aw, bw = a[:, 3:], b[:, 3:]
    return np.column_stack((aw * bv + bw * av + np.cross(av, bv), aw * bw - np.sum(av * bv, axis=1, keepdims=True)))


def encode_role(tracks, skeleton, frames, duration):
    if not 2 <= frames <= 0xffffffff or not 0 < duration <= np.finfo(np.float32).max or np.float32(duration) == 0:
        raise ValueError("Expected at least two frames and a positive finite SEP1 duration.")

    # SEP leaves the actor root alone. Carry its visual motion on COM.
    if ROOT in tracks:
        root_xyz, root_quat = samples(ROOT, tracks[ROOT], frames)
        if CENTER not in tracks and (root_xyz.any() or root_quat[:, :3].any()):
            raise ValueError("Cannot preserve a moving NPC Root without an NPC COM track.")
    payloads = []
    for name in pose_bones(skeleton):
        if name not in tracks:
            continue
        xyz, quat = samples(name, tracks[name], frames)
        if name == CENTER and ROOT in tracks:
            twice_cross = 2 * np.cross(root_quat[:, :3], xyz)
            xyz = root_xyz + xyz + root_quat[:, 3:] * twice_cross + np.cross(root_quat[:, :3], twice_cross)
            quat = compose_rotation(root_quat, quat)
        poses = np.column_stack((xyz, quat)).astype("<f4")
        if not np.isfinite(poses).all():
            raise ValueError(f"Pose exceeds SEP1 numeric range for {name}.")
        if (poses == poses[0]).all():
            poses = poses[:1]
        label = name.encode("utf-8")
        if not 1 <= len(label) <= 255 or any(c < 32 or c == 127 for c in label):
            raise ValueError(f"Invalid SEP1 bone name {name!r}.")
        payloads.append(struct.pack("<BI", len(label), len(poses)) + label + poses.tobytes())
    if not payloads:
        raise ValueError("No tracks bind to NPC COM or its descendants.")
    return struct.pack("<4sIIf", b"SEP1", len(payloads), frames, duration) + b"".join(payloads)


def role_tracks(clip, skeleton):
    if clip.blend_hint:
        raise ValueError("Additive animation requires a base pose. Supply an absolute animation.")
    if clip.original_skeleton_name == ROOT:
        # Annotation names are often empty. Havok binds ordinary clips by index.
        indices = clip.track_to_bone_indices or list(range(len(skeleton.bones)))
        if (len(indices) != len(clip.tracks) or len(set(indices)) != len(indices)
                or any(i < 0 or i >= len(skeleton.bones) for i in indices)):
            raise ValueError("Expected a full skeleton or a unique, in-range track-to-bone binding.")
        return [{skeleton.bones[i]: track for i, track in zip(indices, clip.tracks, strict=True)}]

    if clip.original_skeleton_name != "PairedRoot":
        raise ValueError(f"Unsupported animation skeleton {clip.original_skeleton_name!r}.")
    names = clip.bone_names
    if len(names) != len(clip.tracks) or not all(names) or len(set(names)) != len(names):
        raise ValueError("PairedRoot requires a unique name on every track.")
    tracks = dict(zip(names, clip.tracks, strict=True))
    # Static placement belongs in the manifest. Dropping an animated parent would
    # change the choreography even though both actor clips still looked valid.
    for name in ("PairedRoot", "NPC", "2_"):
        if name in tracks:
            xyz, quat = samples(name, tracks.pop(name), clip.num_frames)
            if not np.allclose(xyz, xyz[0], rtol=0, atol=1e-5) or not np.allclose(
                    np.abs(quat @ quat[0]), 1, rtol=0, atol=1e-8):
                raise ValueError(f"Animated placement on {name} must be baked into each actor's root.")
            print(f"Static {name} anchor (not exported), XYZ {xyz[0]}, XYZW {quat[0]}")
    roles = [{}, {}]
    for name, track in tracks.items():
        bone = name.removeprefix("2_")
        if bone not in skeleton.bones:
            raise ValueError(f"Paired track {name!r} is missing from the supplied skeleton.")
        roles[int(name.startswith("2_"))][bone] = track
    return roles


def convert(clip, skeleton, outputs):
    if not clip or not skeleton:
        raise ValueError("Could not decode the animation or character skeleton.")
    roles = role_tracks(clip, skeleton)
    if len(outputs) != len(roles):
        raise ValueError(f"Expected {len(roles)} SEP output path(s) for this animation.")
    if len({p.resolve() for p in outputs}) != len(outputs):
        raise ValueError("Use distinct output paths for the two roles.")
    for path in outputs:
        if path.suffix.lower() != ".sep" or path.exists() or path.is_symlink():
            raise ValueError(f"Choose a new .sep output file. Cannot write {path}.")

    payloads = []
    for path, role in zip(outputs, roles, strict=True):
        try:
            payloads.append(encode_role(role, skeleton, clip.num_frames, clip.duration))
        except ValueError as error:
            raise ValueError(f"Cannot convert {path.name}: {error}") from error
    created = []
    try:
        for path, data in zip(outputs, payloads, strict=True):
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as stream:
                created.append(path)
                stream.write(data)
    except OSError:
        for path in created:
            path.unlink(missing_ok=True)
        raise
    for path in outputs:
        print(f"Wrote {path} ({clip.num_frames} frames, {clip.duration:g} seconds)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("animation", type=Path, help="Skyrim animation HKX")
    parser.add_argument("output", type=Path, help="New .sep file for the actor or first role")
    parser.add_argument("follower", type=Path, nargs="?", help="Second .sep output for PairedRoot's 2_ tracks")
    parser.add_argument("--skeleton", type=Path, required=True, help="Matching single-actor Skyrim skeleton.hkx")
    parser.add_argument("--decoder", type=Path, required=True, help="PyNifly HKX directory containing anim_skyrim.py")
    args = parser.parse_args()
    try:
        sys.path.insert(0, str(args.decoder.resolve()))
        from anim_skyrim import load_skyrim_animation, load_skyrim_skeleton

        skeleton = load_skyrim_skeleton(args.skeleton)
        clip = load_skyrim_animation(args.animation)
        convert(clip, skeleton, [args.output, args.follower] if args.follower else [args.output])
        if clip.annotations or clip.float_tracks:
            print("SEP1 omits annotation events and float tracks.", file=sys.stderr)
    except (AttributeError, ImportError, OSError, ValueError, KeyError, IndexError, ArithmeticError, struct.error) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
