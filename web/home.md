<!--
  The words on the home page (teamoth.github.io/timbient-modules). Edit them here, like the README:
  - The line starting with # is the page's title; the paragraph under it is the line beneath the title, and the
    paragraph after that is the small line under the download buttons.
  - Each ## starts a section (a box on the page); the sections sit side by side, then stack on a phone.
  - **bold**, *italic*, [link text](https://address), and a blank line between paragraphs.
  - A block between two lines of ``` is shown as code (like the Terminal command).
  The download buttons and the screenshot are part of the page's layout, not this file.
  Saving this file rebuilds the page: it's live about 10-15 minutes later. (This note doesn't show.)
-->

# timbient modules

A pixelated, modular patch-bay playground for ambient and experimental music: sequencers, voices and effects to patch together.

Also: [Windows 32-bit](https://github.com/teamoth/timbient-modules/releases/download/latest/Timbient-Modules-Windows-32bit.zip) · [all downloads](https://github.com/teamoth/timbient-modules/releases/tag/latest)

## What is it?

Well, it's sort of growing and developing as I figure out what I want from an ambient music making app, but where this is different from a DAW is that there isn't just one BPM, and you don't need to input specific notes. Everything *can* be clock-synced together (and there *are* note-entry modules), but the idea is that separate voices can have completely different timings from each other, and you choose a scale, key and range in which notes are generated.

Sessions can be blended!!! While one plays, the next loads in the background, then fades in as the first fades out, keeping the overall level steady. A blend can run over a set time or be moved by hand, by dragging or with a MIDI knob, which makes it easy to drift from one piece to the next in a live set.

The plan is to keep it as CPU light as possible, so that it'll run well on older hardware too, including 32-bit Windows machines.

Things that inspired timbient modules: SunVox, Monome Norns, Polyend Tracker, Modular synths.

[timbient instagram](https://www.instagram.com/timbient/)

## Installing

**Mac** (Intel and Apple Silicon, macOS 10.13 or later): unzip, drag *timbient modules.app* into Applications, then run this once in Terminal (the app isn't signed with an Apple developer certificate):

```
xattr -cr "/Applications/Timbient Modules.app"
```

**Windows**: unzip and run *timbient modules.exe*. If Windows warns, click *More info*, then *Run anyway*.

On some Windows 11 computers, *Smart App Control* blocks the app outright, with no option to run it. If that happens, open *Windows Security* › *App & browser control* › *Smart App Control settings* and choose *Off*, then run the app again. On an up-to-date Windows 11 you can switch Smart App Control back on later from the same place.

**Linux**: unpack and run *timbient-modules*.

Sessions saved from the app can also be played on a phone or tablet with the [web player](player/).

## Licence

Timbient Modules is free and open source, released under the [GNU General Public License, version 3](https://github.com/teamoth/timbient-modules/blob/main/LICENSE). The [source code](https://github.com/teamoth/timbient-modules) is on GitHub, and the open-source projects it builds on are listed in the [credits](CREDITS.md).

## Code signing policy

The Windows downloads are being prepared for free code signing provided by [SignPath.io](https://about.signpath.io), certificate by [SignPath Foundation](https://signpath.org).

Committers and reviewers: [Tim Medlicott](https://github.com/teamoth). Approvers: [Tim Medlicott](https://github.com/teamoth).

Privacy policy: this program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it. (SEND FEEDBACK, in the app's settings, opens a feedback form in your web browser with the app's version and your sound settings filled in; nothing is sent unless you send that form.)
