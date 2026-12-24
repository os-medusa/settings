# Dynamic HEIC wallpaper upstream draft pull requests

These three coordinated source branches were prepared against upstream main and do not contain the reference screenshot or unrelated Medusa features. Open each compare link, use the following English title and body, and choose **Create draft pull request**. Core is the dependency; cross-link actual PR URLs after creation. The GitHub connector could not create the upstream pull requests (403).

## cutefish-core

[Open comparison](https://github.com/cutefishos/cutefish-core/compare/main...os-medusa:cutefish-core:upstream/dynamic-heic-wallpapers?expand=1)

**Title:** feat(appearance): native HEIC wallpaper import and managed stills

**Body (Markdown):**

```markdown
## Summary

First of three coordinated drafts for offline HEIC wallpapers. Import a local HEVC HEIC collection with libheif, validate time-of-day / solar / appearance XMP metadata with Expat and libplist, extract bounded JPEG stills retaining ICC profiles, and publish a digest-keyed managed asset atomically. Static HEIC falls back to its actual primary image. Add gallery registration without changing the active wallpaper, and conservative cleanup avoiding removal of shared/active assets.

The importer runs as a separate native helper, not in the compositor. No video playback, network fetch, bundled Apple artwork or claim of HDR/EDR fidelity. The shared header is installed as `cutefish/wallpaper/heic_asset.h`; the prototype descriptor magic/storage identifiers are retained so existing managed imports remain readable.

## Coordination

Merge core first. Companion drafts: [Settings branch](https://github.com/os-medusa/settings/tree/upstream/dynamic-heic-wallpapers), [compositor branch](https://github.com/os-medusa/cutefish-compositor/tree/upstream/dynamic-heic-wallpapers). No verified existing issue specifically requests dynamic HEIC wallpapers, so no automatic issue closure is claimed. HEIC image viewer issue cutefishos/cutefish-compositor#48 is not a wallpaper request.

Ported from os-medusa/cutefish-core 826d2bf and 215bb9d; the metadata format reference is documented in the importer README.

## Validation

- Real native store/descriptor test compiled and passed locally: schedules, geographic fallback, markers, aliases and conservative collection.
- Generated HEIC codec integration suite added to CI. Full codec fixture validation and desktop execution on the rebased patch remain pending CI. No proprietary media in the generated fixtures.

```

## cutefish-compositor

[Open comparison](https://github.com/cutefishos/cutefish-compositor/compare/main...os-medusa:cutefish-compositor:upstream/dynamic-heic-wallpapers?expand=1)

**Title:** feat(wallpaper): follow dynamic HEIC schedules on desktop and lock screen

**Body (Markdown):**

```markdown
## Summary

Select an imported, local HEIC asset's current still based on its time-of-day, solar or appearance rules. Desktop/lock share the existing cache; clock/time-zone/resume/appearance and coordinate updates refresh the selection. Missing/unreadable phases fall back to the cover. Login screen is unchanged, and no codec/video/network work is introduced into the compositor.

This draft is one of three coordinated HEIC wallpaper changes. The core review branch is https://github.com/os-medusa/cutefish-core/tree/upstream/dynamic-heic-wallpapers and must land first; the reusable upstream CI builds dependencies from their main branches. This draft is not independently mergeable before core is available. No verified related wallpaper issue was found; no issue is automatically closed.

Settings: https://github.com/os-medusa/settings/tree/upstream/dynamic-heic-wallpapers.

## Validation

The changed wallpaper/lock sources and native shell test syntax-check successfully against current headers. Full end-to-end execution is pending CI/desktop validation; generated JPEG fixtures carry no Apple artwork. Ported from os-medusa 6f1345a.
```

## settings

[Open comparison](https://github.com/cutefishos/settings/compare/main...os-medusa:settings:upstream/dynamic-heic-wallpapers?expand=1)

**Title:** feat(wallpaper): import and configure dynamic HEIC wallpapers

**Body (Markdown):**

```markdown
## Summary

Use the native core importer to add local HEIC files, expose schedule and light/dark/solar metadata with preview stages, edit optional local geographic coordinates (no network), and keep imported wallpapers registered after selecting another background. Reuses the shared descriptor validation rather than decoding HEIC in the UI.

This draft is one of three coordinated HEIC wallpaper changes. The core review branch is https://github.com/os-medusa/cutefish-core/tree/upstream/dynamic-heic-wallpapers and must land first; the reusable upstream CI builds dependencies from their main branches. This draft is not independently mergeable before core is available. No verified related wallpaper issue was found; no issue is automatically closed.

Compositor: https://github.com/os-medusa/cutefish-compositor/tree/upstream/dynamic-heic-wallpapers.

## Existing implementation preview

![HEIC wallpaper Settings, screenshot provided from the existing Medusa implementation](https://raw.githubusercontent.com/os-medusa/settings/7542617a81a864e258298dba3a17f94a5dbd5231/screenshots/heic-settings-preview.jpg)

This is a user-provided reference screenshot from the existing Medusa implementation, not execution evidence for the rebased upstream patches.

## Validation

Changed HEIC Settings UI source files and layout regression test syntax-check successfully against current headers. Full UI/CI run remains pending, with generated test media. Ported from os-medusa/settings 1553356 and 1b2f8ab.
```

