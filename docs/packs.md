# Pack format

Place each UTF-8 JSON manifest in `SKSE/Plugins/SkyEmote/Packs/`.
The format is defined by [pack.schema.json](pack.schema.json). The bundled
[vanilla manifest](../assets/SKSE/Plugins/SkyEmote/Packs/vanilla.json) is an example.

`schema` selects format version 1, 2, or 3. Use version 2 or later for facial
expressions and version 3 for direct clip playback. Existing packs load as written. `id` is a stable, lowercase identifier;
`name` is the displayed label. Category IDs are unique within a pack, section
IDs within their category, and emote IDs across the entire pack. Pack IDs are
unique across installed manifests. Preserve IDs when renaming or moving emotes:
the pair `(pack ID, emote ID)` identifies a favorite independently of its labels.

Array order defines the display order of categories, sections and emotes.
A graph-driven emote names one animation graph `event`, preserving its exact case.
`mode: "once"` describes a one-shot animation. Native one-shots finish when the
graph reports `IdleStop`. Optional `duration_seconds` supplies a positive finite
fallback timeout, which stops the animation if no completion arrives. Omit this
field to rely on graph completion and manual/gameplay cancellation.

`mode: "loop"` normally starts an animation that repeats within the graph.
Its event is sent once. For a native one-shot that should repeat, add a positive
finite `repeat_interval_seconds`. This resends the event at that interval without
resetting the graph between repetitions. Pausing the game freezes playback clocks.
Set the interval to the clip's actual duration to avoid cutting off its motion.

`duration_seconds` is valid only for `once`. `repeat_interval_seconds` is valid
only for `loop`. Omit unused timing fields instead of setting them to zero.
Schema 3 also supports a `clip` ID in place of `event`. A pack can contain both
kinds of emote. Put each clip at
`SKSE/Plugins/SkyEmote/Clips/<pack-id>/<clip-id>.sep`. The loader checks these
files automatically. Direct setup steps use `clip` with the existing timing
and state fields. `idle_form`, `allow_movement`, and
`repeat_interval_seconds` apply to graph-driven entries.

Some native animations require Skyrim's idle-form entry path. Optional
`idle_form: "Skyrim.esm|000F64D8"` selects an IDLE record for the main action.
Use the plugin filename and a nonzero local FormID of six or eight hexadecimal
digits, without a load-order prefix. The ID must fit in 24 bits. The plugin must
be loaded and its IDLE record's event must match `event`. Missing records,
wrong form types, mismatched events and rejected starts produce playback errors.
Setup steps still send their graph events directly. Started native forms also
use Skyrim's standalone idle-form exit during Stop or unrelated replacement.

## Direct pose clips

A direct clip applies bone-local animation to the player's third-person model.
It supports in-place one-shots, loops and timed setup steps. A one-shot ends
at the clip's duration by default. `duration_seconds` overrides that stop time.
A setup clip runs once and holds its last sample if its step lasts longer.
To use separate entry and loop clips, set `clip` to the entry and
`loop_clip` to the held state's idle. The entry runs once and holds its
last sample until `entry_seconds` elapses, then the idle loops. Use the
entry clip's duration for `entry_seconds` to play it through.
Direct clips leave actor locomotion, native root control, and bone scale to
Skyrim. Use graph-driven entries for animations that depend on props, Havok
annotations, or engine-driven movement.

## Convert HKX to SEP

Use [hkx_to_sep.py](../tools/hkx_to_sep.py) from the repository root to
convert a spline-compressed Skyrim animation. You need Python 3.10 or
later, NumPy, the PyNifly HKX decoder folder containing
`anim_skyrim.py` and `anim_fo4.py`, and a character `skeleton.hkx` that matches
the animation's bone order. The stock skeleton is in `Skyrim - Animations.bsa`
under `meshes/actors/character/character assets/`.

```bash
export PYNIFLY_HKX="/path/to/PyNifly/io_scene_nifly/hkx"
export SKELETON="/path/to/skeleton.hkx"
python3 tools/hkx_to_sep.py wave.hkx wave.sep \
  --decoder "$PYNIFLY_HKX" --skeleton "$SKELETON"
```

Choose a new output filename. For a solo emote, put `wave.sep` in your
pack's clip folder and use `"clip": "wave"` in a schema 3 manifest.
For two roles, follow the [paired conversion examples](paired-packs.md#convert-the-two-roles).

The converter preserves the decoded frame count, duration and bone-local
poses without retiming, smoothing or changing the loop endpoints. It folds
NPC Root motion into NPC COM for direct playback. For a single actor, use
an `NPC Root [Root]` animation with explicit track-to-bone indices or a
complete set of tracks in skeleton order.

SEP1 stores translation and rotation for NPC COM and its descendants.
The converter skips annotation events and float tracks with a warning.
Use absolute poses with finite transforms and unit bone scales. Bake
additive motion into absolute poses before conversion.

## SEP1 binary format

`.sep` files use this little-endian binary layout:

| Field | Format |
| --- | --- |
| Signature | Four ASCII bytes `SEP1` |
| Track count | Unsigned 32-bit integer |
| Frame count | Unsigned 32-bit integer, at least two |
| Duration | Positive float32 seconds from the first to the last frame |
| Each track | Unsigned 8-bit name length, unsigned 32-bit sample count, then the bone name bytes |
| Each sample | Seven float32 values ordered translation XYZ and quaternion XYZW |

A track has either one constant sample or one sample per frame. Frames are
uniformly spaced across the duration. Bone names match Skyrim's animation
skeleton, which binds tracks for NPC COM and its descendants. Author matching
first and last poses for a seamless loop. The reader requires finite values
and unique nonempty bone names.

## Manifest validation

Unknown fields and unsupported schema versions are invalid. A valid event name
does not establish that the animation graph contains it.

Nesting follows the schema. An emote can contain a setup array with step objects
or a face object with channel maps. A step's fields and channel weights are scalar
values. Deeper nesting is invalid.
Duplicate JSON keys are invalid, as are duplicate IDs in their respective
scopes. Invalid manifests produce diagnostics identifying their filename,
location where available, and reason.

Only regular `.json` files in the pack directory are loaded; discovery is not
recursive and the extension is case-insensitive. Packs are loaded in filename order. The browser places Vanilla before custom
packs. If multiple valid manifests use the
same pack ID, all conflicting manifests are excluded. Other valid packs remain
available when a file cannot be read or fails validation.

## Facial expressions

A playable version 2 entry can include a `description` string. The emote tooltip
shows it below the name and playback mode. Use it for a short explanation of
the motion or its facial expression. The text may contain percentages or other
ordinary punctuation.

A playable version 2 entry can include a `face` object for the local player's
face. A looping emote uses this expression from the start of its first accepted
setup or entry through the loop itself. A one-shot starts its expression with
the main event. The face is released when the emote completes, is stopped, or
is interrupted. Release clears the channels authored by the emote and gives
mood control back to Skyrim. If the player model
has no supported FaceGen data, the body emote still plays.

```json
{
  "id": "chuckle",
  "name": "Chuckle",
  "event": "IdleLaugh",
  "mode": "once",
  "description": "Open laugh with squinted eyes and an open mouth.",
  "face": {
    "mood": "happy",
    "strength": 0.65,
    "modifiers": { "squint_left": 0.15, "squint_right": 0.15 },
    "phonemes": { "big_aah": 0.25 }
  }
}
```

Pair `mood` with `strength`, and use at least one mood, modifier, or phoneme.
All strengths and weights range from 0 to 1. Omitted channels stay under
Skyrim's control. A weight of 0 explicitly sets that channel to zero.
The schema lists the supported names. Each variant can author its own `face`.
Stop actions accept only their command fields.

## Held states and setup

A loop can declare a visible `state`, such as `Reading`. Labels are case-sensitive
and scoped to their pack. `entry_seconds` delays committing that state until the
main event's entry finishes. Omit it when the event enters its held state immediately.
`state_only: true` makes selecting an already achieved state a no-op.

An action can declare `requires_state` and a `setup` array. Each step has an
`event`, positive finite `seconds`, and optional `state_after`. Setup steps run
only as needed to reach the required state. Their order and state labels matter.
When setup is provided, its last step must reach `requires_state` for an action
retaining a held state. Omitting setup makes the action apply only to its already
held or entering required state. Otherwise it does nothing. Selecting another action
while its setup is running preserves the accepted step and elapsed entry time.

A one-shot action with `requires_state` and no target `state` ends that state. It may omit
setup. Ending an inactive state does nothing. Ending an achieved or entering state
plays its exit event without resetting to standing first. Stop remains the
immediate way to clear all playback, including setup and held states.

For example, a page-turn action can require `Reading`, set up `IdleBook_Read`
for its entry duration with `state_after: "Reading"`, then send its page-turn event
while retaining `state: "Reading"`. A read action uses the same state label with
`state_only: true`. Use the actual event names and entry durations for your graph.

Stateful events rejected during a transition are retried every quarter second
for up to four seconds. Entry clocks start only after acceptance. If a follow-up
still fails after reaching a parent state, that state is kept and the action
reports an error. A gesture's `IdleStop` does not discard its declared parent
state. An exit clears the held state when accepted, then completes naturally.

## Stable aliases

Keep IDs stable across updates. If an ID must change, optional root `aliases`
can map an old emote ID to a current one, for example
`"aliases": {"old-wave": "wave"}`. Aliases cannot shadow current emotes or
point to other aliases. Favorites resolve aliases without changing their saved keys.
A missing pack or removed emote does not delete its favorite.

## Variants

An emote can set `variant_of` to a primary emote ID in its own section. It keeps
its own name, event, playback settings and favorite ID. The menu presents the
family as one row with a picker. Chains, self-links and cross-section links are
invalid. Array order defines picker order. Include a parenthesized variant label
in each family member's name, including the primary. Without one the UI adds
`(Default)` or `(Variant N)` when a dropdown is present. The built-in `vanilla` pack always
displays separate rows, including dances and applause.

`allow_movement: true` permits an animation's authored walking motion without
cancelling it on graph speed. The default is false. Gameplay movement buttons,
jumping and other interruption actions still cancel it. This field does not
enable player controls, teleport the actor or bypass other playback guards.

## Installation diagnostics

Optional root `required_files` lists paths relative to Skyrim's Data directory,
using forward slashes. Paths cannot be absolute, contain empty/`.`/`..`
components, backslashes, Windows reserved punctuation or trailing dots/spaces.
Files are checked at startup and may be deployed through mod-manager symlinks.

A generated behavior pack can declare `"graph": {"variable": "MyPackRevision",
"minimum": 1}`. Author an integer variable with this initial revision into the
third-person graph. SkyEmote inspects the loaded template, not a mutable live
value. The minimum is a nonnegative 32-bit integer. Missing, older or unreadable
markers produce installation warnings. They never disable local playback.
A current marker identifies the generated graph revision, not every clip's
correctness. Event acceptance remains the animation graph's decision.
Vanilla needs no generated behaviors or revision marker.

## Stop buttons

A section can include `{"id": "stop-pose", "name": "Stop pose", "action": "stop"}`.
This entry uses the global stop command, including cancelling pending setup.
It has no event, mode or other playback/variant fields and cannot be a variant
parent. It can be favorited like other actions.

`hidden: true` retains an emote for stable ID/favorite lookup while omitting it
from the browser and variant picker. Its default is false. A visible variant requires a visible primary. A hidden variant
can still supply the matching exit for an active held pose. On a family of
state exits, the browser selects the variant whose `requires_state` matches
the active state in the same pack. Favorites keep their explicit saved variant.
