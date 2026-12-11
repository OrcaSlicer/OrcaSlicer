# Porca

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="resources/images/porca_logo_dark.svg">
  <img src="resources/images/porca_logo_light.svg" alt="Porca" width="320">
</picture>

Porca is a desktop FFF slicer for projects that span multiple plates and printers. It extends OrcaSlicer's C++/wxWidgets application. Each plate keeps its own printer profile, nozzle, materials, print settings and slice result. Named stages group plates by assembly step.

**[Download Beta](https://github.com/Strata-Print-Works/PorcaSlicer/releases)** · [Website](https://porca.strataprintworks.com/) · [Release Notes](resources/porca-release-notes.txt) · [Report an Issue](https://github.com/Strata-Print-Works/PorcaSlicer/issues)

![Voron Trident 350 project with 19 print beds arranged in seven assembly stages](docs/screenshots/voron-trident/build-overview.jpg)

## Plates and stages

In **Prepare**, beds appear at their relative physical sizes. Select a plate to edit its setup. Drag its title to move the bed and its parts together. Changing its printer preserves model scale and placement.

For new projects, the default is controlled by **Preferences → Control → Configure each plate independently**. Existing Orca projects open with their shared setup unless you enable independent plates.

- **Reuse settings.** Choose **⋯ → Copy print settings** on the source plate, then **⋯ → Apply copied print settings** on a destination. Porca checks the process settings against the destination printer and applies them in one undo step. The destination keeps its printer and material assignments.
- **Arrange parts.** Align and space parts, fill a bed with copies, or preview a packing plan across compatible plates. Moving a part between material palettes lets you review unresolved filament assignments.
- **Slice at the scope you need.** Slice a plate, a stage or the project. Preview toolpaths, compare two slice results at the same physical height, and export filament estimates for the selected scope.

<details>
<summary>Explore the Voron Trident workspace (19 plates, seven stages)</summary>

![Prepare with a gantry plate selected and its printer and process settings visible](docs/screenshots/voron-trident/prepare-stage-map.jpg)

![The Z drives and frame stage with separate plates for drives, accents and cable chain](docs/screenshots/voron-trident/z-drives-and-frame.jpg)

![Five plates of skirt and LCD parts grouped in one stage](docs/screenshots/voron-trident/skirts-and-lcd.jpg)

![Top view of the skirt plates showing how individual parts are arranged](docs/screenshots/voron-trident/skirt-plates-from-above.jpg)

</details>

## Production tracking

After a successful print, choose **Mark plate done** from the plate’s **⋯** menu or the **Production** tab. This records one usable copy of each part on the plate. For a partial success, use **Record a print** to enter the usable quantities. A plate shows **Done** when its parts meet their targets. A stage shows **Done** when every plate in it is done.

**Before** — Z drives and Z accents are done. Cable chain is the last open plate.

![Z drives and frame stage with checkmarks on the first two plates and Cable chain still open](docs/screenshots/voron-trident/stage-before.jpg)

**After** — marking Cable chain done completes the stage. The demo goes from 20 of 24 parts ready to 24 of 24.

![The same three plates with checkmarks and the stage heading “Done · Z drives and frame”](docs/screenshots/voron-trident/stage-after.jpg)

Production keeps a history of accepted parts. **Undo mark done** reopens the stage if a plate falls below target. The screenshots use manually recorded demo results. [Production tracking details](docs/HLSD/production-mode.md)

<details>
<summary>View part quantities in the full Trident project</summary>

![Production showing 11 of 187 parts ready, with quantities for each assembly tool](docs/screenshots/voron-trident/production-progress.jpg)

</details>

## Projects and printers

- **Project files.** Porca saves standard `.3mf` files with optional metadata for plate setups, positions, stages, intended printers and production progress. Connection addresses and credentials stay local. Other slicers may discard the extra metadata on save. [Project compatibility](docs/HLSD/independent-plate-setups.md)
- **Multiple projects.** Open projects in tabs within one app instance. Each tab retains its camera, undo history and slice results. Save All writes edited projects, and local checkpoints support recovery after an interruption. [Project tabs and recovery](docs/HLSD/project-tabs.md)
- **Printer control.** Add supported LAN printers through discovery or by address. In **Devices**, inspect a printer’s camera, progress, temperatures and available controls while keeping the active plate’s destination. Capabilities vary by printer and integration. [Device support](docs/HLSD/device-control-coverage.md)

## Builds and previews

Porca development builds target macOS, Windows and Linux. Preview packages use ad hoc signing on macOS and are unsigned on Windows. [Build artifacts](https://github.com/Strata-Print-Works/PorcaSlicer/actions/workflows/build_all.yml?query=branch%3Amain) · [Porca releases](https://github.com/Strata-Print-Works/PorcaSlicer/releases) · [Release notes](resources/porca-release-notes.txt)

<details>
<summary>Opening unsigned preview builds on macOS and Windows</summary>

- **macOS:** After dragging `Porca.app` into **Applications**, if macOS blocks the first launch or says the app is damaged/unverified, run:
  ```sh
  xattr -dr com.apple.quarantine /Applications/Porca.app
  ```
  or open **System Settings → Privacy & Security** and choose **Open Anyway**.
- **Windows:** When SmartScreen prompts on the installer or app, choose **More info → Run anyway**.

</details>

With dependencies installed and a Release build tree configured at `build/prototype` with `BUILD_TESTS=ON`, build the application and run the quick offline checks from the repository root:

```sh
python3 scripts/build_porca.py OrcaSlicer porca_unit_tests
python3 scripts/verify_offline.py quick
```

Use `--build-dir <path>` with both scripts for another configured tree. [Build and verification guide](docs/development-builds.md) · [Feature map](docs/feature-map.md) · [Workflow demos](docs/demos) · [Repository instructions](AGENTS.md)

## Provenance and license

Porca is based on [OrcaSlicer](https://github.com/SoftFever/OrcaSlicer), which builds on [Bambu Studio](https://github.com/bambulab/BambuStudio), [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer) and [Slic3r](https://github.com/Slic3r/Slic3r). Inherited source and resources retain their copyright notices. [GNU Affero General Public License, version 3](LICENSE.txt)

The pressure advance calibration pattern includes work adapted from Andrew Ellis’ generator and Sineos’ Marlin generator under GPLv3. The optional Bambu networking plugin uses non-free Bambu Lab libraries under separate terms.
