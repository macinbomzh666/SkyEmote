#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate local SkyEmote pose tracks from Skyrim SE's vanilla animation archive."""

import argparse
import ctypes
import ctypes.util
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory

import numpy as np


CHARACTER = "meshes/actors/character/"
SKELETON = CHARACTER + "character assets/skeleton.hkx"
ANIMATIONS = {
    CHARACTER + "animations/dlc01/paired_vampfeedfront.hkx":
        ("vampire-feed", "vampire-feed-partner"),
    CHARACTER + "animations/paired_h2hkillmoveslama.hkx":
        ("unarmed-finisher", "unarmed-finisher-receiver"),
    CHARACTER + "animations/paired_1hmkillmoveb.hkx":
        ("one-handed-finisher", "one-handed-finisher-receiver"),
    CHARACTER + "animations/patch_1.5/paired_2hwkillmovechopkick.hkx":
        ("two-handed-finisher", "two-handed-finisher-receiver"),
    CHARACTER + "animations/patch_1.5/paired_dwkillmovedualslash.hkx":
        ("dual-wield-finisher", "dual-wield-finisher-receiver"),
}
OUTPUT = Path("SKSE/Plugins/SkyEmote/Clips/playerhub-paired")
ROOT = "NPC Root [Root]"
CENTER = "NPC COM [COM ]"


def decompress_lz4_frame(data):
    library = ctypes.util.find_library("lz4")
    if not library:
        raise ValueError("Install liblz4 to read Skyrim SE's animation archive.")
    lz4 = ctypes.CDLL(library)
    size_ptr = ctypes.POINTER(ctypes.c_size_t)
    lz4.LZ4F_createDecompressionContext.argtypes = [ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint]
    lz4.LZ4F_decompress.argtypes = [ctypes.c_void_p, ctypes.c_void_p, size_ptr, ctypes.c_void_p, size_ptr, ctypes.c_void_p]
    lz4.LZ4F_freeDecompressionContext.argtypes = [ctypes.c_void_p]
    for name in ("LZ4F_createDecompressionContext", "LZ4F_decompress", "LZ4F_freeDecompressionContext"):
        getattr(lz4, name).restype = ctypes.c_size_t

    expected, = struct.unpack_from("<I", data)
    decoded = ctypes.create_string_buffer(expected)
    source = data[4:]
    consumed = ctypes.c_size_t(len(source))
    produced = ctypes.c_size_t(expected)
    context = ctypes.c_void_p()
    if lz4.LZ4F_createDecompressionContext(ctypes.byref(context), 100):
        raise ValueError("Could not open the LZ4 decoder.")
    try:
        status = lz4.LZ4F_decompress(context, decoded, ctypes.byref(produced), source, ctypes.byref(consumed), None)
        if status or consumed.value != len(source) or produced.value != expected:
            raise ValueError("Incomplete or invalid LZ4 archive entry.")
        return decoded.raw
    finally:
        lz4.LZ4F_freeDecompressionContext(context)


def read_assets(archive, wanted):
    with archive.open("rb") as stream:
        magic, version, start, flags, folders, files, _, name_bytes, _ = struct.unpack("<4s8I", stream.read(36))
        if magic != b"BSA\0" or version != 105 or start != 36 or flags & 3 != 3:
            raise ValueError("Expected the Skyrim SE animation BSA with folder and file names.")
        counts = [struct.unpack("<QIIQ", stream.read(24))[1] for _ in range(folders)]
        if sum(counts) != files:
            raise ValueError("Invalid BSA file count.")
        entries = []
        for count in counts:
            length = stream.read(1)[0]
            folder = stream.read(length).rstrip(b"\0").decode("cp1252").lower().replace("\\", "/")
            for _ in range(count):
                _, size, offset = struct.unpack("<QII", stream.read(16))
                entries.append((folder, size, offset))
        names = stream.read(name_bytes).rstrip(b"\0").split(b"\0")

        assets = {}
        for (folder, size, offset), name in zip(entries, names, strict=True):
            filename = folder + "/" + name.decode("cp1252").lower()
            if filename not in wanted:
                continue
            stream.seek(offset)
            data = stream.read(size & 0x3fffffff)
            if len(data) != size & 0x3fffffff:
                raise ValueError(f"Truncated asset {filename}.")
            if flags & 0x100:
                data = data[1 + data[0]:]
            if bool(flags & 4) != bool(size & 0x40000000):
                data = decompress_lz4_frame(data)
            assets[filename] = data
    missing = wanted - assets.keys()
    if missing:
        raise ValueError(f"Missing archive entries: {', '.join(sorted(missing))}")
    return assets


def compose_rotation(a, b):
    av, bv = a[:, :3], b[:, :3]
    aw, bw = a[:, 3:], b[:, 3:]
    return np.column_stack((aw * bv + bw * av + np.cross(av, bv), aw * bw - np.sum(av * bv, axis=1, keepdims=True)))


def convert_role(source, skeleton, prefix):
    tracks = dict(zip(source.bone_names, source.tracks, strict=True))
    frames = source.num_frames
    center = skeleton.bones.index(CENTER)
    root = skeleton.bones.index(ROOT)
    if skeleton.parents[center] != root:
        raise ValueError("Unexpected Skyrim skeleton center parent.")

    def samples(name):
        track = tracks[prefix + name]
        xyz = np.asarray(track.translations, dtype=np.float64)
        quat = np.asarray(track.rotations, dtype=np.float64)
        if xyz.shape != (frames, 3) or quat.shape != (frames, 4) or not np.allclose(track.scales, 1, atol=.001):
            raise ValueError(f"Unexpected animation track for {prefix}{name}.")
        norms = np.linalg.norm(quat, axis=1, keepdims=True)
        if not np.isfinite(xyz).all() or not np.isfinite(norms).all() or (norms < 1e-7).any():
            raise ValueError(f"Invalid pose samples for {prefix}{name}.")
        return xyz, quat / norms

    # The engine reference uses the role's initial offset. Keep its moving root
    # in the COM track so direct playback can leave the reference root alone.
    root_xyz, root_quat = samples(ROOT)
    payloads = []
    for index, name in enumerate(skeleton.bones):
        parent = index
        while parent >= 0 and parent != center:
            parent = skeleton.parents[parent]
        if parent != center:
            continue
        # Some paired rigs omit eye or skirt helpers or scale an unused prop out of view.
        # Keep the hand attachment tracks, which carry the equipped models.
        if prefix + name not in tracks and (name == "NPCEyeBone" or name.startswith("SkirtBBone")):
            continue
        if name == "AnimObjectR" and not np.allclose(tracks[prefix + name].scales, 1, atol=.001):
            continue
        xyz, quat = samples(name)
        if index == center:
            twice_cross = 2 * np.cross(root_quat[:, :3], xyz)
            xyz = root_xyz + xyz + root_quat[:, 3:] * twice_cross + np.cross(root_quat[:, :3], twice_cross)
            quat = compose_rotation(root_quat, quat)
        poses = np.column_stack((xyz, quat)).astype("<f4")
        if (poses == poses[0]).all():
            poses = poses[:1]
        label = name.encode("ascii")
        payloads.append(struct.pack("<BI", len(label), len(poses)) + label + poses.tobytes())
    return struct.pack("<4sIIf", b"SEP1", len(payloads), frames, source.duration) + b"".join(payloads)


def prepare(archive, output, decoder):
    if output.is_relative_to(Path(__file__).resolve().parents[1]):
        raise ValueError("Choose a local output directory outside the SkyEmote source checkout.")
    sys.path.insert(0, str(decoder))
    from anim_skyrim import load_skyrim_animation, load_skyrim_skeleton

    assets = read_assets(archive, {SKELETON, *ANIMATIONS})
    clips = {}
    with TemporaryDirectory(prefix="skyemote-vanilla-") as temp:
        skeleton_path = Path(temp, "skeleton.hkx")
        skeleton_path.write_bytes(assets[SKELETON])
        skeleton = load_skyrim_skeleton(skeleton_path)
        if not skeleton:
            raise ValueError("Could not read the vanilla Skyrim skeleton.")
        for path, roles in ANIMATIONS.items():
            clip_path = Path(temp, Path(path).name)
            clip_path.write_bytes(assets[path])
            source = load_skyrim_animation(clip_path)
            if (source.original_skeleton_name != "PairedRoot" or source.blend_hint or source.num_frames < 2
                    or not np.isfinite(source.duration) or source.duration <= 0
                    or len(set(source.bone_names)) != len(source.tracks)):
                raise ValueError(f"Unexpected vanilla paired clip {path}.")
            for role, prefix in zip(roles, ("", "2_"), strict=True):
                clips[role] = convert_role(source, skeleton, prefix)
    directory = output / OUTPUT
    directory.mkdir(parents=True, exist_ok=True)
    for role, data in clips.items():
        with TemporaryDirectory(prefix=".vanilla-clip-", dir=directory) as temp:
            clip = Path(temp, role + ".sep")
            clip.write_bytes(data)
            clip.replace(directory / clip.name)
    print(f"Wrote {len(clips)} local pose clips to {directory}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, required=True, help="Skyrim - Animations.bsa")
    parser.add_argument("--decoder", type=Path, required=True, help="PyNifly HKX directory containing anim_skyrim.py")
    parser.add_argument("--output", type=Path, required=True, help="Local staging directory outside the source checkout")
    args = parser.parse_args()
    try:
        prepare(args.archive, args.output.resolve(), args.decoder.resolve())
    except (ImportError, OSError, ValueError, KeyError, IndexError, struct.error) as error:
        parser.exit(1, f"{error}\n")
