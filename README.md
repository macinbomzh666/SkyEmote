# SkyEmote

An SKSE emote menu with a bundled vanilla catalogue, favorites and optional
animation packs. Press `[` during gameplay or select SkyEmote from Risa’s
All In One Menu when it manages the shortcut. Hold `]` to open the favorites
wheel. Point to an emote, scroll to change pages and release to play.

Use **Actor** to choose your character or a nearby humanoid NPC. In
**Paired**, choose a partner to play an emote with an NPC or pair two NPCs.
Local pairs work without PlayerHub.

Direct pose packs support Steam Skyrim 1.5.97, 1.6.640, 1.6.1170, and 1.7.104.
GOG 1.6.1179 support is experimental. These packs play
locally without a behavior patch. Solo playback works without PlayerHub.
When PlayerHub 3.2.0 or newer exposes its API, SkyEmote requests a pose
stream for every accepted animation, including schema v1 and v2 packs
such as GSPoses. Paired invitations require PlayerHub on both PCs.

See [settings and usage](docs/settings.md), the [solo pack format](docs/packs.md),
[paired dance packs](docs/paired-packs.md) and [third-party notices](THIRD_PARTY_NOTICES.md).

Pack authors can [convert Skyrim HKX animations to SEP clips](docs/packs.md#convert-hkx-to-sep)
and validate paired manifests with the [paired pack JSON Schema](docs/paired-pack.schema.json).

SKSE plugins can [list solo emotes and request playback](docs/selection-api.md)
through the optional selection API.

## Build on Fedora 44

Run from this repository's directory. The paths below use `~/skyemote` as an
example location for the external MSVC toolchain and Wine prefix; adjust them
to where you installed those tools.

```bash
sudo dnf install -y cmake ninja-build git python3 wine binutils

export PATH="$HOME/skyemote/tools/msvc/bin/x64:$PATH"
export WINEPREFIX="$HOME/skyemote/tools/wine-prefix"
export WINEDEBUG=-all

bash tools/check.sh
```

The output is `build/linux/SkyEmote.zip`. Install it with a mod manager.
It contains `SKSE/Plugins/SkyEmote.dll` and license notices.

Stand proud, the Nocturnal section, Sit cross-legged and Pray use pose clips
generated from your Skyrim SE animation archive. To prepare these clips,
use Python 3.10 or later, NumPy, liblz4 and the PyNifly HKX decoder directory.

```bash
python3 -B tools/prepare_vanilla_solo.py \
  --archive "/path/to/Skyrim - Animations.bsa" \
  --decoder "/path/to/PyNifly/io_scene_nifly/hkx" --output ../skyemote-vanilla-clips
```

Install the generated directory as a companion mod alongside SkyEmote.

The local pipeline builds dependencies, runs functional tests through Wine,
builds the plugin and verifies the ZIP. It stops on failure. To rerun only the
functional tests after configuration:

```bash
cmake --build --preset checks
ctest --preset checks
```

Our toolchain was MSVC 19.51.36260.0 / Windows SDK 10.0.26100.0 through
[msvc-wine](https://github.com/mstorsjo/msvc-wine), Wine 11.20, CMake 4.3.0 and
Ninja 1.13.2. CMake downloads checksum-pinned dependency sources and installs the
Windows x64 libraries into `build/prefix`, using the dynamic MSVC CRT and
standard-library formatting. Existing build outputs are reused on subsequent
runs. CommonLib and Dear ImGui are built from pinned sources during the plugin build.
