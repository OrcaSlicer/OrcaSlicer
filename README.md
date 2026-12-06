<p align="center">
  <img alt="OrcaSlicer logo" src="resources/images/OrcaSlicer.png" width="120">
</p>

<p align="center">
  Based on <a href="https://github.com/OrcaSlicer/OrcaSlicer">OrcaSlicer</a> — open-source FFF slicer for Bambu, Prusa, Creality, Voron, and many others.<br>
  Official site: <a href="https://www.orcaslicer.com/">orcaslicer.com</a> · <a href="https://discord.gg/P4VE9UY9gJ">Discord</a><br>
  <sub>⚠️ Fake download sites exist (e.g. orca-slicer[.]com). Use <a href="https://www.orcaslicer.com/">orcaslicer.com</a> or <a href="https://github.com/OrcaSlicer/OrcaSlicer/releases">GitHub Releases</a> only.</sub>
</p>

---

# OrcaSlicer mm-wave

**Unofficial combo fork:** multimaterial / independent **prime towers** + **[Wave Overhangs](https://github.com/dennisklappe/OrcaSlicer-WaveOverhangs)**, rebased on current [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) `main`.

[![Download portable](https://img.shields.io/github/v/release/slava29r/OrcaSlicer?include_prereleases&label=Download%20mm-wave&style=for-the-badge)](https://github.com/slava29r/OrcaSlicer/releases/tag/v2.6.0-dev-mm-wave)
[![Tower PR](https://img.shields.io/badge/upstream-PR%20%2315667-181717?style=for-the-badge&logo=github)](https://github.com/OrcaSlicer/OrcaSlicer/pull/15667)
[![Dev branch](https://img.shields.io/badge/branch-combo%2F2.6--mm--wave-blue?style=for-the-badge)](https://github.com/slava29r/OrcaSlicer/tree/combo/2.6-mm-wave)

> **⚠️ Not an official OrcaSlicer release.** Experimental tower and grouping options; test on your printer before production prints.

## Why this fork

On earlier printers (single-nozzle **Flashforge AD5M**, later multi-colour **AD5X** through one nozzle) I mostly **avoided** multi-material jobs — stock behavior was good enough for what I printed.

That changed with a **toolchanger** (**Flashforge Creator 5**): real multi-material became part of everyday printing, and the **prime tower** started to matter. The default tower felt **unstable** — easy to **lift off the bed**, **delaminate**, and waste purge volume on tall sparse layers. I began changing how the tower is built and where each filament purges.

At the same time I relied on the “magic” of **[Wave Overhangs](https://github.com/dennisklappe/OrcaSlicer-WaveOverhangs)** and did not want to give them up. The goal of this repository is **both** in one tree that **tracks upstream OrcaSlicer** so fixes and profiles keep flowing in.

### Зачем этот форк (кратко)

Раньше на обычном принтере я почти не печатал мультиматериал. С **Creator 5 (toolchanger)** столкнулся с башней по‑настоящему: неустойчивость, отрыв от стола, расслоение — стал дорабатывать башню и группировку материалов. Параллельно хотел оставить **Wave Overhangs** и жить на актуальном **upstream** — получился этот combo-форк.

## What is in the build

| Area | What it does |
|------|----------------|
| **Multimaterial prime tower** | Each filament prints on **its own material** in the column (e.g. PLA core / PETG skin) so unlike plastics are not stacked in alternating layers. Upstream track: [PR #15667](https://github.com/OrcaSlicer/OrcaSlicer/pull/15667). Material tables: [PR #14495](https://github.com/OrcaSlicer/OrcaSlicer/pull/14495) by [@ianalexis](https://github.com/ianalexis). |
| **Independent towers (alpha)** | Separate Type 2 tower **per filament group** on the bed; position towers independently; toolchange **before** travel to the next tower. Mutually exclusive with the column multimaterial tower. |
| **Purge into brim** | Reorders the **first tower layer** so purge and brim work together ([before](https://github.com/slava29r/OrcaSlicer/releases/download/v2.6.0-dev-mm-wave/before.png) / [after](https://github.com/slava29r/OrcaSlicer/releases/download/v2.6.0-dev-mm-wave/after.png)). |
| **Wave Overhangs** | Ported from [dennisklappe/OrcaSlicer-WaveOverhangs](https://github.com/dennisklappe/OrcaSlicer-WaveOverhangs) — report wave-algorithm issues **there**; combo/integration issues here or in #15667. |
| **Upstream sync** | Development on [`combo/2.6-mm-wave`](https://github.com/slava29r/OrcaSlicer/tree/combo/2.6-mm-wave); periodic merges from [OrcaSlicer/OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) `main`. |

## Screenshots

### Independent towers

![Independent towers in the plater](https://github.com/slava29r/OrcaSlicer/releases/download/v2.5.0-dev-mm-wave/Independent_towers_accel.png)

### Multimaterial column tower (on) vs stock alternating layers (off)

| Multimaterial tower enabled | Stock tower behavior |
|----------------------------|----------------------|
| ![Multimaterial tower](https://github.com/slava29r/OrcaSlicer/releases/download/v2.5.0-dev-mm-wave/mmtower_on.png) | ![Stock tower](https://github.com/slava29r/OrcaSlicer/releases/download/v2.5.0-dev-mm-wave/mmtower_off.png) |

![Tower settings in the UI](https://github.com/slava29r/OrcaSlicer/releases/download/v2.5.0-dev-mm-wave/2026-09-19_main.png)

### Printed towers & material grouping

![Printed tower](https://github.com/slava29r/OrcaSlicer/releases/download/v2.5.0-dev-mm-wave/printed_tower.jpg)
![Compatibility grouping](https://github.com/slava29r/OrcaSlicer/releases/download/v2.5.0-dev-mm-wave/compability_towers.jpg)

### Wave Overhangs

Wave printing in this build follows [Dennis Klappe’s fork](https://github.com/dennisklappe/OrcaSlicer-WaveOverhangs) (algorithm, settings, and documentation). See that repository for examples and the parameter reference.

## Download

Windows portable builds: **[Releases → v2.6.0-dev-mm-wave](https://github.com/slava29r/OrcaSlicer/releases/tag/v2.6.0-dev-mm-wave)**.

Run **`OrcaSlicer_portable.bat`** so profiles stay in the `data` folder next to the executable (see release notes). Version string in the app: **2.6.0 MMWAVE** (fork marker).

## Branches in this repository

- **`combo/2.6-mm-wave`** — active mm-wave development (default branch for this fork).
- **`feature/multimaterial-prime-tower`** — same commits, head of [PR #15667](https://github.com/OrcaSlicer/OrcaSlicer/pull/15667).
- **`main`** — periodic fast-forward to upstream `main` (vanilla OrcaSlicer without mm-wave features).

---

## Upstream OrcaSlicer (reference)

This fork inherits the full upstream feature set (calibration tools, tree supports, Klipper/PrusaLink, belt & IDEX modes, and so on). For **official installers**, the **[settings wiki](https://www.orcaslicer.com/wiki)**, **build instructions**, release notes, sponsors, and license details, see the upstream repository:

**[OrcaSlicer/OrcaSlicer → README](https://github.com/OrcaSlicer/OrcaSlicer/blob/main/README.md)** · [Releases](https://github.com/OrcaSlicer/OrcaSlicer/releases/latest) · [How to build](https://www.orcaslicer.com/wiki/how_to_build)

License: **AGPL-3.0** (same as upstream). Optional Bambu networking plugin uses non-free Bambu libraries.
