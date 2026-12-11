# Contributing to Porca

Open pull requests against `main` in `Strata-Print-Works/PorcaSlicer`. Describe the change, the platforms you tested, and any effects on existing projects or printer profiles. See the [build and verification guide](docs/development-builds.md) for local checks.

## Report a problem

Open an issue on [GitHub Issues](https://github.com/Strata-Print-Works/PorcaSlicer/issues) with the Porca version (from **Help → Troubleshoot Center**), operating system, steps to reproduce and what you saw. Remove printer addresses, access codes and personal file paths from attachments. You can also reach Strata Printworks by email. [Contact Strata Printworks](mailto:hello@strataprintworks.com) · [Report a security issue privately](SECURITY.md)

## Bring in an OrcaSlicer update

In a maintainer checkout, `origin` points to Porca and `upstream` points to OrcaSlicer. To set up a fresh clone, run:

```sh
git clone https://github.com/Strata-Print-Works/PorcaSlicer.git
cd PorcaSlicer
git remote add upstream https://github.com/OrcaSlicer/OrcaSlicer.git
git config remote.pushDefault origin
```

For each update, use a fresh topic branch based on the latest Porca main. Replace `sync/orca-update` with a name for that update.

```sh
git fetch origin
git fetch upstream
git switch --no-track -c sync/orca-update origin/main
git merge --no-ff upstream/main
```

Resolve conflicts on the topic branch and run the affected checks. Push the topic to Porca and open a pull request against `main`. Include the upstream commit and verification results. After review, use **Create a merge commit** so Git retains the upstream ancestry for the next update.

When resolving CI conflicts, check which jobs can publish packages, update tags or write to other repositories. Keep upstream deployments scoped to OrcaSlicer. Porca builds and pull requests run without signing credentials. Keep local credentials out of tracked files, build artifacts and test logs.
