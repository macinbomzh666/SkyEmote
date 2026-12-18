# Paired dance packs

SkyEmote 1.6 loads paired dances from UTF-8 JSON files in
`Data/SKSE/Plugins/SkyEmote/PairedPacks/` at startup when PlayerHub is present.
Each file defines one pack. Both players need the same clips and placement.
Adding dances requires no DLL rebuild or behavior generation.

For example, save this manifest as `social.json` and place the matching
`step-lead.sep` and `step-follow.sep` files in
`Data/SKSE/Plugins/SkyEmote/Clips/social/`.

```json
{
  "schema": 1,
  "id": "social",
  "name": "Social dances",
  "dances": [
    {
      "id": "step",
      "name": "Side step",
      "leader": "step-lead",
      "follower": "step-follow",
      "right": 0,
      "forward": 80,
      "turn": 180,
      "loop": true
    }
  ]
}
```

All shown fields are required. Use a unique pack ID and unique dance IDs
within the pack. IDs and clip stems start with a lowercase ASCII letter and
may contain lowercase letters, digits, dots, underscores and hyphens.
Use a valid folder name for the pack. SkyEmote reserves `playerhub-paired`
for the built-in pairs. Display names may be translated.

- The optional `"roles": ["Right", "Left"]` field replaces the two default
  role names in the menu and invitations. The first label describes the
  `leader` clip and the second describes the `follower` clip. The inviter
  starts with the first role when selecting a pack.
- Supply two distinct SEP1 clips with the same frame count and duration.
  Set `loop` to false for a single performance.
- Position the follower relative to the leader using `right` and `forward`
  in Skyrim units and `turn` in degrees. Zero degrees faces the same way,
  180 faces back. Keep the start marks within the 600-unit pairing radius.
  SkyEmote inverts the placement when the inviter chooses Follower.
- File order and translated names do not affect invitations. Changing a pack
  or dance ID, placement, repetition or motion data can change the invitation
  ID. Distribute updates to both players together.

Malformed manifests and duplicate pack IDs are excluded. A missing clip or
mismatched duration disables the affected dance. Check the menu diagnostics
and SkyEmote log for the file and reason.

## Optional height adjustments

Add a top-level `"height_fit": {"leader": 1.03, "follower": 1.0, "range": 0.08}`
to opt in for every dance in a pack. Set the two reference scales to the
skeleton sizes used to author the clips. For each role supply two more SEP1
files next to the base clip. For example, `step-lead.sep` needs both
`step-lead-tall-leader.sep` and `step-lead-tall-follower.sep`. Each variant
contains absolute poses for the bones that change, with the same timing as
the base clip. Omitted bones keep their original poses.

SkyEmote measures the loaded third-person skeletons when preparing a pair.
Divide each measured scale by its reference to get ratios A and B in role
order. Their mean scales the starting separation. The signed difference
`(A - B) / (A + B)` selects the taller role's variant. The blend reaches
full strength at the specified range and stops there. Author the variants
at ratios `1 + range` and `1 - range` and swap them for the other direction.
Keep horizontal NPC COM travel at its reference distance in both files.
SkyEmote compensates for that travel during playback. Check the logged
`Paired fit` values on both clients if their displayed heights differ.
