# Packaging, dependencies and storage

Background: `docs/HLSD/python-plugin-wheel-installation.md`.

## What the interpreter provides

The app embeds Python 3.12. Plugin code shares one interpreter, one `sys.path`, one `sys.modules`
and one dependency directory with every other plugin: separate install folders are not an
isolation boundary, so avoid generic top-level module names and global monkey-patching.

`orca` is a built-in module, not a pip package. Do not add it to `dependencies`.

## Dependencies from a .py plugin

Declare them in the PEP 723 block:

```python
# /// script
# requires-python = ">=3.12"
# dependencies = ["numpy>=2", "pillow"]
# ///
```

On load, `PluginLoader::install_packages` runs the bundled uv with the bundled interpreter into
`{data_dir}/python/packages/<abi tag>/`, the shared package directory. It runs without a package
index and without downloading a Python, so the package must be available to uv as configured.
A failed install fails the load with the uv error.

`requires-python` is stored but not checked against the bundled interpreter.

Wheels placed next to the entry `.py` are also extracted to `__whl_extracted__/<stem>/` and added
to `sys.path`.

## Wheel plugins

A `.whl` can be the entry package itself:

- Identity (`name`, `version`, `description`, `author`) comes from its `METADATA`, and
  `Requires-Dist` becomes the dependency list.
- The entry package is the distribution's import name. The wheel is installed by uv into
  `__whl_extracted__/<entry package>/` and imported from there as a package.
- The stored wheel, the sidecar and the plugin data folder are not touched by a reinstall.
- Do not rely on the wheel's `.data` layout: files can be relocated by installation. Derive
  resource paths from the package `__file__` and verify against the installed layout.
- Native extensions may stay loaded after unload, so replacing them can need an app restart.

## What lands on disk

| Path | Content |
| --- | --- |
| `{data_dir}/orca_plugins/<folder>/<file>.py` or `.whl` | the installed package |
| `{data_dir}/orca_plugins/<folder>/.install_state.json` | enabled flags, capability flags, permissions |
| `{data_dir}/orca_plugins/<folder>/__whl_extracted__/` | wheel entries and dependency wheels |
| `{data_dir}/orca_plugins/config.json` | per-capability config, keyed by plugin key, capability name and type |
| `{data_dir}/orca_plugins/plugin_data/<plugin_key>/` | `orca.host.plugin.storage()` |
| `{data_dir}/python/packages/<abi>/` | shared Python dependencies |
| `{data_dir}/log/` | app log |

## Versioning

`version` in the manifest is the plugin version. It is stored with each capability config entry
(`get_config_version()` returns the version that last wrote it), so a new release can detect and
migrate old config. Cloud plugins compare it for updates. Use a monotonic version.

## Config and state

- Capability config: `self.get_config()` / `self.save_config()`; JSON object; one entry per
  (plugin key, capability type, capability name). `config.json` also holds preset overrides.
- Keep the config small and JSON-serializable. Store paths, not open handles.
- Anything large or binary goes in `orca.host.plugin.storage()`.
- Module-level globals die on reload. Nothing persists between loads except the config and files
  you wrote.

## Shipping files with the plugin

Non-Python files (textures, assets, HTML) can sit next to the entry file in the install folder.
Read them relative to `__file__`:

```python
HERE = os.path.dirname(os.path.abspath(__file__))
```

They are readable at runtime because the plugin folder is under `data_dir()`, and writable too,
which is why you should keep your own writes in `storage()` instead.
