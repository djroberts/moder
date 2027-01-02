# Patches

Factory patches live in the repo under `presets/Patches/<Category>/<Name>.moderpatch`. The build
(`moder_presets` target) copies `presets/` to the user preset folder (`~/Documents/Moder/Presets`, or
`-DMODER_PRESET_DIR=...`), so they show up in `Patches/` there. Your own patches go next to them
(Save As defaults to `User/`).

In the plugin, the patch bar in the header shows `CATEGORY / Name`: click it for a menu by category
(plus Init, Save As..., Show Patch Folder), or step through all patches with `<` / `>`. The loaded patch
name travels with the host session.

## Categories

Bass, Leads, Pads, Keys, Plucks, Bells, Strings, Brass, Arps, FX: eight each, plus 20 WaveChain blends spread over them, five physical strings in Plucks and five per category on the
Analog / Metallic / Texture / Geometry wavetables and the generated single cycles, each layering two or more oscillators
or slots of different types, and five more per category of wilder layers (slot warps, chaotic tables, spectral lenses,
odd arp modes), and a second set of 20 WaveChain blends, two per category (synced steps, per-step pan, pinned
steps, loop ranges) — 225 in total — plus six on the phase distortion slot (Reso Thump, Phase Piano, Line Choir,
Trap Sweep, Ring Glass, PD Section). The first five are ordered from bread and
butter to wild (e.g. Bass: Round Sub, Juno Pluck Bass, Reese Tide, Acid Squelch, Vowel Monster); the last
three layer two oscillators, mixing every slot type between them.
Every patch has a description, velocity and the mod wheel do something musical, and all are
level-matched (about -20 dB RMS for a held fifth, peaks under -1 dBFS).

## Generator

The factory patches are built by `tools/patchgen/PatchGen.cpp` through the real processor API
(parameters by plain value or choice name, inserts, bus FX, mod routes, sources, arp / mod sequencer
steps), then level-matched and saved. Edit the definitions there and regenerate:

```sh
cmake --build build --target moder_patchgen moder_presets   # sources must be installed first
rm -rf presets/Patches && build/tests/moder_patchgen presets/Patches
build/tests/moder_patchgen /tmp/out "Ring Glass,PD Section"  # only these (name contains one of the parts)
build/tests/moder_patchgen --list                          # every parameter id, range, default
```

It fails loudly on an unknown parameter, choice, field or missing source file.

## File format

XML: a `ModerPatch` holding the processor state (`MODER`) as it differs from Init. PARAM children equal
to Init's value, root properties equal to Init's and child trees (FX, ZONEMAP, FM, ...) identical to
Init's are left out. Loading starts from Init and applies the patch, so a patch saved by an older
version still loads (missing ids keep their defaults; unknown ids are skipped). Source paths are stored
as `@presets/...` relative to the preset folder.

```xml
<ModerPatch name="Acid Squelch" category="Bass" version="1">
  <Description>One saw, a resonant 18 dB lowpass ...</Description>
  <MODER mod1_dst="voice_fx1_cutoff" patch_name="Acid Squelch" patch_category="Bass">
    <PARAM id="osc1_octave" value="-1.0"/>
    ...
  </MODER>
</ModerPatch>
```

`name` should match the file name and `category` the folder (the plugin tests check this).

## Tests

`moder_plugin_tests` loads every patch in `presets/Patches`, checks name / category, renders a note
(audible, finite, not clipping wildly), checks that saving it again gives the same patch, and that
Init saves as an empty patch.
