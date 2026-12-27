# Settings

## Optional launcher

Risa’s All In One Menu can open and close SkyEmote through its V5 interface.
Risa manages the main menu shortcut while the entry is included. Exclude
SkyEmote to use your own menu key again. Your configuration, Quick Emote,
Stop, favorite bindings and invitation replies are unchanged. The menu key
also works when Risa is absent or registration fails. While Risa manages
SkyEmote, Settings shows the configured Risa launcher key.

## Actors

Choose an **Actor** above the catalogue. The player is selected by default,
followed by nearby humanoid NPCs with loaded models. Both **Actor** and
**Partner** use Skyrim's `ActorTypeNPC` keyword for local NPCs. This includes
adults and children. Custom races need the same keyword to appear.
An asterisk marks an actor currently playing a SkyEmote animation. The state
row and status message show the selected actor's playback.

Play an emote, then switch actors to start another one. **Stop animation**
stops the selected actor. **Stop all animations** ends SkyEmote's playback
across all actors. For a local pair, stopping either actor ends both roles.
The gameplay Stop key, gesture wheel and Quick Emote still target the player.

If your character stays frozen in a pose after moving or stopping an emote,
select your character in **Actor**. On level ground, press **Unstuck**
next to the Stop buttons.
This ends your current emote, including both roles of a local pair, and
briefly puts your character into ragdoll so Skyrim can play its get-up
animation. It also works after the emote has ended. Avoid ledges and steep slopes.

For solo and local paired emotes, SkyEmote asks NPCs to leave any chair,
bed or workstation they are using, then temporarily pauses their normal
AI routine. While SkyEmote holds the NPC, it suppresses ambient greetings,
conversations and new furniture use. Direct clips also keep the requested
weapon stance. A short weapon transition can finish while the pose continues.
The NPC's animation graph stays active. For a solo emote,
SkyEmote places the NPC in front of your character, facing your direction.
SkyEmote releases its temporary package before Skyrim writes a save and can
resume it in the current session. Loading a save ends all SkyEmote playback.
Stop, completion and interruption also return the NPC to their normal routine.

During a solo emote or local pair, SkyEmote holds the NPC's horizontal
position and facing. Solo emotes authored with `allow_movement` can still move.

SkyEmote yields to combat, scripted scenes, player dialogue, forced
displacement and model changes. Direct clips need a compatible skeleton. Graph-driven emotes need
the event in the selected NPC's behavior graph. Some packs register their
events only for the player.

## Paired emotes

Choose the first actor in **Actor**, then open **Paired** and choose a
**Partner**. Nearby NPCs have an **(NPC)** suffix. For two local actors,
choose a paired emote and the first actor's part, then select **Play paired
emote**. When your character takes either role, SkyEmote moves the NPC into
position beside you. For two NPCs, SkyEmote places the formation in front of
your character and orients it to your heading. Both roles keep the emote's
authored positions and relative facing. SkyEmote uses the nearby floor height
when available. Local pairs work without PlayerHub and play at their authored speed.

During a local pair, SkyEmote temporarily disables character collisions for both
dancers. Other characters may walk through them. When you take either role,
SkyEmote also toggles Skyrim's player collision setting in memory. Small physics
shifts are compensated visually. Moving your character deliberately still ends
your own dance. SkyEmote restores the collision settings it changed when
playback ends and before saving.

### PlayerHub invitations

With PlayerHub installed, the **Partner** list offers nearby online players
only while your own character is selected in **Actor**. Choose one and
select **Send invite**. Selecting an NPC offers your character and other
nearby NPCs as local partners.
SkyEmote opens a pose window for accepted player solo animations, including
schema v1 and v2 packs such as GSPoses, and releases it when playback ends.
If PlayerHub is absent or cannot open a window, solo playback continues locally.

Both players need updated SkyEmote builds for paired invitations. The signal
uses PlayerHub’s skeleton stream. Helmets can stay on, and the signal leaves
the actor’s facial expression alone. **Show paired invitation popups** is on
by default in the **Paired** tab. Press **Y** or **N** during gameplay,
or use the reply buttons at the top of any SkyEmote tab. If you kept an
older INI with `PairInvitePopups=0`, turn the option on to use Y/N.

SkyEmote, KombatMode, Synchrony and any other mod using the shared invitation
queue show one invitation at a time. The visible invitation gets its own reply
keys. You can also use SkyEmote's reply buttons when its invitation reaches the
front. Received SkyEmote invitations expire after about 25 seconds, including
time spent waiting in the queue.

Both partners agree on a future start time. SkyEmote advances each pose by
half the local round-trip time so it reaches the server near the intended
point in the animation. With a 70 ms ping, the lead is 35 ms. SkyEmote also
redraws the nearby partner at the same point in the animation locally.

In the **Paired** tab, automatic ping uses PlayerHub’s own reading when
SkyEmote recognizes the loaded DLL. If the reading is missing, SkyEmote
can estimate ping by timing a TCP connection to the selected gateway or
custom server. It checks for an existing game connection to that address
first, sends no gameplay data, and waits at least 30 seconds between probes.
A gateway estimate can be lower than the full round trip to the server.
If both sources fail, automatic ping turns off for the session and the
slider defaults to 70 ms. An explicit manual setting persists across sessions.

The lead is capped at 200 ms. A manual ping of zero disables compensation.
In SkyEmote.ini, `PairRoundTripMs=-1` selects automatic mode.

Paired clips use their authored tracks and starting offsets. Hand contact
can vary with character height.

Paired emotes use the inviter’s starting height as their visual floor.
The invitee’s actor still settles on the local terrain. On a slope, the
shared pose can appear above or below that terrain. Authored lifts and
steps keep their vertical motion.

With paired emotes available, SkyEmote checks UTC in the background over
UDP port 123. Each round queries Google (`time.google.com`), Cloudflare
(`time.cloudflare.com`) and Tencent (`ntp.tencent.com`) in that order.
SkyEmote uses the fastest reading confirmed by another reply from the
same service. It adjusts future paired starts without changing Windows time.
The **Paired** tab shows the clock status below the ping.
Checks repeat about every 15 minutes. Without a fresh estimate SkyEmote
silently uses the PC clock. SkyEmote 1.6.1 can still invite and accept
in either direction and uses its own PC clock.

If a message goes missing, SkyEmote retries while the handshake still has
time. If the start time looks inconsistent, the invitee tries a local
countdown. Both players still need to confirm the start.
Timing may drift on a retry.
For troubleshooting, compare the matching `invite` numbers under
`Pair timing` in both SkyEmote logs.

### Paired packs

When more than one pack is available, choose **Paired pack** in the
**Paired** tab, then **Paired emote** and **Actor’s part**. The
**Base** pack contains the original paired emotes, dances and finishers.
Use a broad, flat area for traveling steps and lifts.

For online invitations, both players need SkyEmote 1.6 or newer and the same
[paired dance pack](paired-packs.md). Each player uses their local copy of the
dance, so different revisions can appear out of sync. An absent or invalid
dance produces an unavailable message. Original pairs retain deprecated
1.5.2 compatibility. A 1.5.2 invitee uses its own clock check for original pairs
and ignores invitations for added dances.

## Vanilla paired actions

Choose a nearby player and select Feed or one of the four finishers in
the **Paired** tab. Pick the inviter’s part and send the invite. The other
player sees the activity and their part, then chooses **Yes** or **No**.
Stand on level ground and hold position after accepting. Move or use
**Stop animation** to interrupt the action.

The available actions are Feed, Unarmed Finisher, One-Handed Finisher,
Two-Handed Overhead Crush and Dual-Blade Combo. The overhead
crush starts with both players standing and follows the chop with a kick.
The combo uses a vanilla sequence of cuts with both hands. An armed performer can use any equipped weapon.
The performer draws it after both players agree. With empty hands, the
same clip plays without a weapon. Unarmed Finisher plays with empty hands.
Once a finisher completes with matching motion
from the performer, the receiver briefly falls and gets up through
Skyrim’s normal recovery. The actions leave health and vampire progression alone.

These actions use pose tracks generated from each player’s own copy of
`Skyrim - Animations.bsa`. On Linux, use Python 3 with NumPy, liblz4, and a local
PyNifly HKX decoder that provides `anim_skyrim.py`.

```bash
python3 tools/prepare_vanilla_pairs.py \
  --archive "$SKYRIM_DATA/Skyrim - Animations.bsa" \
  --decoder "$PYNIFLY_HKX" \
  --output "$LOCAL_VANILLA_PAIRS"
```

Use an output directory outside the source checkout. Stage its `SKSE` directory
at the root of a local mod on each PC, then start Skyrim. Each action appears when
both of its tracks load. Keep the generated tracks local.

## Configuration

SkyEmote stores settings in `SkyEmote.ini` under the SKSE documents folder,
typically `Documents/My Games/Skyrim Special Edition/SKSE/SkyEmote/UserData`.
Profiles using the same SKSE documents folder share these settings and favorites.
On first launch SkyEmote imports an existing `Data/SKSE/Plugins/SkyEmote.ini`
and adds defaults for missing keys. The original file stays in place.
The user INI is editable while Skyrim is closed. Changes apply at startup.

```ini
[Input]
MenuKey=26
StopKey=0
QuickEmoteKey=0
QuickEmoteTimeoutSeconds=5
GestureWheelKey=27
MouseSensitivity=1.0

[Display]
UIScalePercent=100
PairInvitePopups=1

[Playback]
PairRoundTripMs=-1
FacialExpressionIntensity=85
OverrideFacialExpression=0
FacialExpressionPreset=smile
```

`MenuKey` is a decimal DirectInput keyboard scan code. The default `26` is the
physical `[` key on a US keyboard. `27` is `]`. The menu key cannot be unbound.
Zero, Escape (`1`) and other invalid values use `26`.
Restart Skyrim after editing the file manually.

`StopKey` uses the same scan codes. Its default `0` is unbound. A bound key runs
Stop animation during gameplay or free camera, while the menu, gesture wheel and Quick Emote
are inactive. Inside the menu, use the Stop animation button. Typing,
pause/loading screens, other menu input contexts and loss of focus suppress the
shortcut. Open menu, Stop, Quick Emote and the gesture wheel must use distinct keys.
Invalid/conflicting INI values leave optional bindings unbound.

`QuickEmoteKey` uses the same scan codes and defaults to `0` (unbound).
`QuickEmoteTimeoutSeconds` sets how long Quick Emote waits for a favorite.
It defaults to five seconds and is configured only in the INI. Missing,
nonfinite or nonpositive durations use that default.

`GestureWheelKey` defaults to `27` (the **]** key). Use `0` to disable it.
Existing menu, Stop and Quick Emote bindings take priority on startup.
The wheel uses raw mouse movement scaled by `MouseSensitivity`.

`MouseSensitivity=1.0` uses Skyrim's native menu-cursor handler. Cursor positions
are converted from the game's cursor dimensions to the render buffer dimensions,
so there is no separate resolution multiplier on that path. Larger values speed
up the menu cursor, smaller values slow it down. This does not change Skyrim's
camera sensitivity or preferences.

The slider reads `fMouseHeadingSensitivityMin:Controls` and
`fMouseHeadingSensitivityMax:Controls` from Skyrim and divides them by the
player's current `fMouseHeadingSensitivity:Controls`. Thus `1.0` is the current
native setting and the endpoints express Skyrim's look-sensitivity range as
multipliers. The lower endpoint is extended to half that native minimum and
the upper endpoint to three times that native maximum. Limits refresh whenever
the menu opens. An INI sensitivity outside those limits resets to `1.0` and
saves that default. If limits are unavailable, the slider is disabled. Edit the INI only before starting Skyrim.

The **Settings** tab changes playback and input controls while Skyrim is running.
**UI scale** adjusts menu text, buttons, spacing, and the cursor sprite from
75% to 200%. It defaults to 100% and saves to `[Display] UIScalePercent` when
you finish adjusting the slider. The window opens at a size based on the game
viewport and can be resized by dragging its edge.

**Facial expression intensity** runs from 0% to 150% and defaults to 85%. The
slider scales the mood and facial weights of the current emote and future emotes.
At 0%, the active face clears while the body animation continues. At 100%, the
expression plays at its authored strength. Higher settings boost the expression
up to each facial channel's maximum. The setting saves to
`[Playback] FacialExpressionIntensity` when a slider edit ends.

**Use one expression for all emotes** is off by default. When enabled, the next
emote uses the selected preset, including emotes from packs without expressions.
**Test expression (5 seconds)** sits beside the preset dropdown and previews
the selected face at the current intensity. You can test with the override
unchecked. An emote's face resumes if the emote is still playing when the test
ends. At 0%, the button remains clickable and leaves the face unchanged.
The checkbox and preset save when changed.

SkyEmote reads JSON face presets from `SKSE/Plugins/PosePresets/Face`.
Reopen the menu after saving or editing a shared preset. The picker groups
presets by category, with **Custom** above **Premade**. A custom preset with a
source label appears under a heading such as **GModPose - Custom**. A missing
saved override falls back to the emote's own expression.

Bundled presets live in `SKSE/Plugins/SkyEmote/Presets/Face` and load at startup.
Use the [face pose schema](face-pose.schema.json) for either folder. Omit a
channel to leave it alone. Use a weight of `0` to explicitly clear it.

When a compatible pose editor is active, the current expression can hold even
after an emote or test ends. Face edits in the pose editor take precedence.
On leaving the editor, an expired expression clears and a playing emote uses
its current face.

Drag the sensitivity slider to apply it immediately. Click the menu key button, then
press a replacement keyboard key. During rebinding, Escape restores `[` and
keeps the menu open. Switching tabs or closing the menu cancels rebinding.
The Stop animation, Quick Emote and gesture wheel buttons display `...` when unbound.
Click a button and press a key, or press Escape to unbind. Right-click also
unbinds. Assigning another global binding's key is rejected while capture stays
active. Restoring `[` for Open menu clears any conflicting optional binding.
Reset input settings restores `[` for the menu, `]` for the wheel, unbound Stop/Quick Emote and sensitivity
`1.0`. It preserves the INI-only timeout.

Changes save automatically to the INI when a slider edit ends, a key is rebound,
or the menu closes. Other INI settings are preserved. If writing fails, changes
still apply for the current game session. The footer reports the failure and
`SkyEmote.log` records the file path and operating-system error codes.

Press the configured key to open or close the menu. Escape also closes it.
While editing search, the configured key types normally. Use Escape to close.
Open it during gameplay with a living, loaded player. It closes when loading,
opening another application menu, losing focus, dying or losing the renderer.
The menu consumes gameplay input while open and uses a software cursor.

Hold **]** to open the gesture wheel. Move the mouse toward a favorite and
release the key to play it. Scroll down or up to cycle through pages of eight.
Favorites keep their saved order and variant. Unavailable entries stay dimmed.
Release in the center or on an empty or unavailable slot, or press Escape,
to cancel. Losing focus, opening another menu or losing the renderer also
cancels selection. Add favorites with **+** in SkyEmote.

Quick Emote enables favorite shortcuts without opening the menu or showing a
cursor. Press its activation key, then a favorite key. Player and camera
controls stay blocked until a favorite is selected, Escape is pressed or the
timeout expires. Other keys do not extend the timeout. Escape/timeout release
controls without stopping an existing emote. Losing focus or leaving gameplay
also releases capture. The menu's last tab and search are preserved.

Quick Emote also releases capture when another input context covers or replaces
its cursor context, or another plugin enables text entry. If a context covers
ours, cursor-context cleanup waits until it leaves. Opening SkyEmote or arming
Quick Emote waits for that cleanup. An overlay that leaves the context stack and
text-entry count unchanged cannot be detected by these checks.

Selecting a solo emote ends the previous animation. It starts when the
player’s hands are ready. The transition takes up to four seconds. Stop cancels a pending selection
without forcing Skyrim out of its weapon transition. Closing the menu
keeps the animation playing. Moving, jumping, attacking, drawing weapons or
activating something cancels it. Attack and block clicks cancel playback only
when they reach Skyrim’s attack handler. Clicks consumed by an overlay such
as Risa should leave playback running. Being in combat alone does not block emotes.

The state row identifies a held pose and whether it is transitioning. Related
buttons reuse that state. You can select Turn one page, Raise a glass or Float
idle directly from standing and their setup will run first. Repeatedly selecting
Read book, Hold drink or an already achieved Rise does not restart its entry.
Stand proud, Nocturnal, Sit cross-legged and Pray play as direct poses on the
third-person model.
Use Stand proud's variant picker to choose Hands on hips or Arms crossed.
Nocturnal's Rise ends in a floating idle. You can switch idles or look to
either side while raised. Go under puts the model below ground until you
Rise again. The character's position stays in place.
Stop and gameplay interruptions release the current pose, including during
the rise or descent. These poses need the locally generated Vanilla pose clips.
Addon state labels in the menu resolve to emote names while internal state IDs
remain unchanged.

## Emotes in other mods

Other SKSE plugins can use the [selection API](selection-api.md) to show
installed solo emotes in their own menus and request playback on your
character. Choosing an emote and playing it are separate actions. The
request uses SkyEmote's normal playback checks.

## Solo animation speed

Under **Settings → Playback**, use **Solo animation speed** to set a speed
from **0.1x** to **10.0x**. **Reverse** changes direction from the current pose.
Both controls apply during playback for the actor selected at the top of the
menu. Each actor starts at 1.0x and forward and keeps its own setting while
available in the actor list.
Paired emotes play at their authored speed to stay synchronized.

Direct clips support both controls. Setup, state entry and state exit clips
play forward at the selected speed. A solo one-shot started in reverse begins
at the end and finishes at the beginning.

For graph-driven emotes, including schema 1 and 2 Pandora packs, SkyEmote
looks for a unique active clip with a generator name or HKX filename stem
that matches the emote event. Supported one-shots and loops use the selected
multiplier on their authored speed. Clips with authored graph transitions
and one-shots with event triggers play forward. Some behaviors use clip names
or playback modes that SkyEmote cannot retime. Hover over the controls during
playback to check whether the current emote supports them.

## Search

The search bar stays above the tabs. Typing deselects all browsing tabs and
shows matching emotes below the tab bar. Results come from every loaded pack,
category and section. Only emote names match, ignoring ASCII letter case.
Results use the same labels as Favorites: `Emote (Pack -> Category)`.
Pack, category and section names do not affect matching. Results keep their
play, variant and favorite controls.

Click Settings, Favorites or a pack tab to open its full page while keeping
the query. Editing the query returns to results with all tabs unselected.
Clearing it restores the last browsing page. The query and current view survive
closing and reopening the menu. Search has no separate tab.

## Favorites

Use `+` to save an emote and `-` to remove it. The Favorites tab lists saved
emotes with their pack and category. Uninstalled entries remain removable.

Each favorite has a binding button at its right edge. It shows `...` when
unbound, or the assigned key when bound. Click it and a tooltip prompts you to
press a keyboard key. The prompt stays visible while rebinding. Press Escape
to clear the binding. Backspace also clears it. Right-click clears it directly.
Assigning an occupied key moves that key from its previous favorite. The Open menu key is reserved. Settings warns if it shadows a favorite.
Stop or Quick Emote can share a favorite's key because they work in different
contexts. To use the activation key as a favorite, press it again after arming
Quick Emote.

With the menu open, pressing a bound key plays its saved emote and closes the
menu. For example, bind a dance to `1`, then use `[` followed by `1`. Shortcuts
work across catalogue tabs, but stay inactive during search typing or key
rebinding. With the menu closed, favorite shortcuts work only while Quick Emote
is armed. An unavailable favorite keeps its binding. Invoking it reports an
error in the menu, or ends Quick Emote and logs a warning. Removing a favorite
also removes its binding. Switching away from Favorites cancels an unfinished
binding.

Favorites and their hotkeys live in `SkyEmote.favorites.json` beside the
[settings file](#configuration). On first launch SkyEmote copies existing
favorites from `Data/SKSE/Plugins/SkyEmote.favorites.json` or, for older
installations, `SkyEmote/favorites.json` in the SKSE documents folder.
Migration depends on the old files still being present at first launch.

Each save keeps the previous copy as `.bak`. A missing file is restored
from its backup before trying older locations. A damaged favorites file
stays intact and edits are disabled. Updates preserve favorites from
temporarily unavailable packs and their assigned keys.

The open menu owns a cursor input context and consumes input before forwarding
it to downstream plugins. Plugins that intercept input earlier or read the
keyboard independently can still receive those keys.

## Browsing

Choose a pack tab and category, or Favorites. Search stays visible below the
state row, above the tabs, while scrolling. It matches emote, pack, category
and section names. It does not filter Settings. `L` marks a looping action. The arrow beside an
emote opens its variants and plays the selected variant. Every dropdown choice,
including the default, has a parenthesized label. Vanilla actions have
separate rows. An empty arrow slot keeps buttons aligned.

The menu starts at 85% of screen width. Pack and category tabs stay visible while
only the emote list scrolls. Each page retains its own scroll position.
Wide windows stack whole sections in the shorter of two columns, preserving
section order within each column. A single section uses the full width.
Favorites use two columns and include pack/category names.
Hover a button for its full name, looping/one-shot classification, and any pack description.
A separator marks the one-line footer for status and error/warning counts.
Full diagnostics are written to `SkyEmote.log` alongside the other SKSE logs.

Installation warnings are yellow and separate from malformed-pack errors.
They report files missing at startup or a missing/older/unreadable loaded graph
revision. Reinstall/deploy the pack, regenerate its behaviors if required and
restart Skyrim. Warnings never block trying a local animation. A revision
marker is diagnostic metadata, not proof that every animation works. The bundled
vanilla catalogue does not require Pandora generation.

Use the global Stop button to end floating.

Tabs are ordered Settings, Favorites, Vanilla, then custom packs in filename
order. The first opening selects Favorites. Later openings return to the last
selected tab and category during the current game session.
The menu uses Sovngarde Light with a dark palette and plain rectangular borders.
If the font file is unavailable, it uses ImGui's embedded font.

Harkon groups the four Walk and explain gestures under World. Stand proud enters
its held stance directly, skipping the turning/backward furniture-entry motion.
Sit cross-legged and Pray play their original entry once and then hold the pose
without putting the player into Skyrim's seated state. Move or use Stop animation
to release either pose. Pray standing is a separate emote.
