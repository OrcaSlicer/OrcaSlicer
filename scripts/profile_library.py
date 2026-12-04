#!/usr/bin/env python3
"""Build the profile library (docs/HLSD/profile-library.md) from the profile validator's export.

    profile_library.py fold  --raw RAW --channel nightly|release --orca-version V --commit SHA
                             [--tag TAG] [--current FILE] --out OUT.json
    profile_library.py stamp --in FOLDED.json [--recorded VERSION] [--now YYYYmmddHHMM] --out OUT[.gz]

`fold` turns `OrcaSlicer_profile_validator --export-library` output into the published format,
checks that the result decodes back to exactly the per-model, per-nozzle answers it came from, and
prints `changed=true|false` against the channel's current file. The folded file has no `version`:
`stamp` sets it, just before a publish, to a value above the one recorded for the channel, and writes
the gzip the readers download. Everything here is the standard library only, so the unit tests in
scripts/tests run with a bare python3.
"""

import argparse
import datetime
import gzip
import hashlib
import io
import json
import re
import sys

SCHEMA = "orca.profile_library.v1"
CHANNELS = ("nightly", "release")
VERSION_RE = re.compile(r"^(\d+\.\d+\.\d+)_(\d{12})$")
STAMP_FORMAT = "%Y%m%d%H%M"


class LibraryError(Exception):
    """The library can't be built or read as asked."""


# --- Folding -------------------------------------------------------------------------------------


def answers_by_model(raw):
    """{model: {nozzle: set of filament ids}}: a filament fits a model and nozzle when any of the
    model's printer presets on that nozzle accepts it (D27)."""
    answers = {}
    for printer in raw["printers"]:
        nozzles = answers.setdefault(printer["model"], {})
        nozzles.setdefault(printer["nozzle"], set()).update(printer["filaments"])
    return answers


def fold(raw, channel, orca_version, commit, tag=None):
    """The published document without `version`, folded from the raw export."""
    if channel not in CHANNELS:
        raise LibraryError("unknown channel %r" % channel)
    if (channel == "release") != bool(tag):
        raise LibraryError("a release file needs --tag, and a nightly file takes none")

    known = set(raw["filaments"])
    everywhere = set(raw["everywhere"])
    answers = answers_by_model(raw)
    missing = (everywhere | {i for p in raw["printers"] for i in p["filaments"]}) - known
    if missing:
        raise LibraryError("the export lists filaments it does not name: %s" % ", ".join(sorted(missing)))

    models = {}
    for name, model in raw["models"].items():
        nozzles = list(model["nozzles"])
        by_nozzle = answers.get(name, {})
        fits_some_nozzle = set().union(*by_nozzle.values()) if by_nozzle else set()
        limits = {}
        for fid in fits_some_nozzle:
            on = [n for n in nozzles if fid in by_nozzle.get(n, set())]
            if len(on) != len(nozzles):
                limits[fid] = on
        models[name] = {
            "vendor": model["vendor"],
            "model_id": model["model_id"],
            "nozzles": nozzles,
            "filaments": sorted(fits_some_nozzle - everywhere),
            "hidden": sorted(everywhere - fits_some_nozzle),
            "nozzle_limits": limits,
        }

    doc = {
        "schema": SCHEMA,
        "channel": channel,
        "filaments": {fid: raw["filaments"][fid] for fid in sorted(known)},
        "everywhere": sorted(everywhere),
        "printer_models": models,
        "source": {"orca_version": orca_version, "commit": commit, "bundles": dict(raw["bundles"])},
    }
    if tag:
        doc["source"]["tag"] = tag
    doc["source"]["data_hash"] = data_hash(doc)
    check_round_trip(doc, answers)
    return doc


def data_hash(doc):
    """sha256 of the document without `version` and `source`, as compact JSON with sorted keys."""
    body = {k: v for k, v in doc.items() if k not in ("version", "source")}
    canonical = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return "sha256:" + hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def check_round_trip(doc, answers):
    """Raise unless decoding `doc` with the reading rules gives exactly `answers` for every model and nozzle."""
    lib = Library(doc)
    for name, model in doc["printer_models"].items():
        for nozzle in model["nozzles"]:
            want = answers.get(name, {}).get(nozzle, set())
            got = lib.fits_model(name, nozzle)
            if got != want:
                raise LibraryError("round trip failed for %s at %s: %d extra, %d missing (%s)" % (
                    name, nozzle, len(got - want), len(want - got), ", ".join(sorted(got ^ want)[:5])))


# --- Writing -------------------------------------------------------------------------------------


def _is_scalar(value):
    return not isinstance(value, (dict, list))


def dumps(doc):
    """Sorted keys, with a container of scalars on one line when short, and one entry per line
    otherwise, so a diff between two files reads as a list of changes."""
    def render(value, indent):
        if _is_scalar(value):
            return json.dumps(value, ensure_ascii=False)
        items = sorted(value.items()) if isinstance(value, dict) else list(value)
        if not items:
            return "{}" if isinstance(value, dict) else "[]"
        children = [v for _, v in items] if isinstance(value, dict) else items
        if all(_is_scalar(c) for c in children):
            one_line = json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(", ", ": "))
            if len(one_line) + indent <= 100:
                return one_line
        pad = " " * (indent + 2)
        if isinstance(value, dict):
            lines = ["%s%s: %s" % (pad, json.dumps(k, ensure_ascii=False), render(v, indent + 2)) for k, v in items]
            return "{\n" + ",\n".join(lines) + "\n" + " " * indent + "}"
        lines = [pad + render(v, indent + 2) for v in items]
        return "[\n" + ",\n".join(lines) + "\n" + " " * indent + "]"
    return render(doc, 0) + "\n"


def gzip_bytes(text):
    """Gzip with a fixed header (no name, mtime 0), so the same text always gives the same bytes."""
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, compresslevel=9, mtime=0) as gz:
        gz.write(text.encode("utf-8"))
    return buf.getvalue()


def read_document(path):
    """A library file, gzipped or not."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] == b"\x1f\x8b":
        data = gzip.decompress(data)
    return json.loads(data.decode("utf-8"))


# --- Versions ------------------------------------------------------------------------------------


def base_version(orca_version):
    """2.6.0 from 2.6.0-dev or 2.6.0+build."""
    match = re.match(r"^(\d+\.\d+\.\d+)", orca_version)
    if not match:
        raise LibraryError("not an OrcaSlicer version: %r" % orca_version)
    return match.group(1)


def next_version(orca_version, recorded, now):
    """`<x.y.z>_<UTC minute>`: the current minute, or one minute past the recorded stamp when that
    is not earlier, so a channel's versions only go up."""
    stamp = now
    if recorded:
        match = VERSION_RE.match(recorded)
        if not match:
            raise LibraryError("not a library version: %r" % recorded)
        floor = datetime.datetime.strptime(match.group(2), STAMP_FORMAT)
        if datetime.datetime.strptime(now, STAMP_FORMAT) <= floor:
            stamp = (floor + datetime.timedelta(minutes=1)).strftime(STAMP_FORMAT)
    version = "%s_%s" % (base_version(orca_version), stamp)
    if not VERSION_RE.match(version):
        raise LibraryError("not a library version: %r" % version)
    return version


def stamp(doc, recorded, now):
    """A copy of `doc` with its `version` set. `data_hash` leaves `version` out, so the hash still
    matching proves nothing else changed, and catches a document whose hash is stale."""
    stamped = dict(doc)
    stamped["version"] = next_version(doc["source"]["orca_version"], recorded, now)
    if data_hash(stamped) != doc["source"]["data_hash"]:
        raise LibraryError("the document's data_hash does not match its data")
    return stamped


def changed(doc, current):
    """Whether `doc` should replace `current`: there is none, its data differs, or for the release
    channel it names another stable tag (D30)."""
    if current is None:
        return True
    if current.get("source", {}).get("data_hash") != doc["source"]["data_hash"]:
        return True
    return doc["channel"] == "release" and current.get("source", {}).get("tag") != doc["source"].get("tag")


# --- Reading -------------------------------------------------------------------------------------


class Library:
    """One library file, read by the rules every reader follows."""

    def __init__(self, doc):
        if not isinstance(doc, dict) or doc.get("schema") != SCHEMA:
            raise LibraryError("not an %s file" % SCHEMA)
        self.doc = doc
        self.by_id = {}
        for name, model in doc.get("printer_models", {}).items():
            if model.get("model_id"):
                self.by_id.setdefault(model["model_id"], []).append(name)

    def filament(self, fid):
        return self.doc.get("filaments", {}).get(fid)

    def models_with_id(self, model_id):
        return sorted(self.by_id.get(model_id, [])) if model_id else []

    def fits_model(self, name, nozzle):
        """The ids that fit model `name` on `nozzle`, or None when the model has no such nozzle."""
        model = self.doc["printer_models"][name]
        if nozzle not in model["nozzles"]:
            return None
        fits = (set(self.doc.get("everywhere", [])) - set(model.get("hidden", []))) | set(model.get("filaments", []))
        limits = model.get("nozzle_limits", {})
        return {fid for fid in fits if fid not in limits or nozzle in limits[fid]}


def lookup_filament(libs, order, fid):
    """The product `fid` in the first file that knows it, with only the fields the format defines."""
    for channel in order:
        found = libs[channel].filament(fid)
        if found is not None:
            return {"file": channel, "vendor": found["vendor"], "name": found["name"], "type": found["type"]}
    return None


def lookup_model(libs, order, model_id):
    """The model with `model_id` in the first file that knows it, or a reason."""
    for channel in order:
        names = libs[channel].models_with_id(model_id)
        if len(names) > 1:
            return {"file": channel, "reason": "shared", "models": names}
        if names:
            model = libs[channel].doc["printer_models"][names[0]]
            return {"file": channel, "name": names[0], "vendor": model["vendor"], "nozzles": model["nozzles"]}
    return {"reason": "unknown_model"}


def lookup_fits(libs, order, model_id, nozzle):
    """The filaments that fit the model with `model_id` on `nozzle`, or a reason."""
    found = lookup_model(libs, order, model_id)
    if "reason" in found:
        return found
    fits = libs[found["file"]].fits_model(found["name"], nozzle)
    if fits is None:
        return {"file": found["file"], "reason": "unknown_nozzle", "nozzles": found["nozzles"]}
    return {"file": found["file"], "filaments": sorted(fits)}


def model_list(nightly, release):
    """The model list a picker offers: nightly's models, plus release's models whose exact name
    nightly lacks, with nightly's id first and empty ids left out, as [vendor, name, model_id] rows."""
    rows = {}
    for lib in (nightly, release):
        if lib is None:
            continue
        for name, model in lib.doc["printer_models"].items():
            if name not in rows:
                rows[name] = [model["vendor"], name, model["model_id"]]
    return [row for row in rows.values() if row[2]]


# --- Command line --------------------------------------------------------------------------------


def utc_minute():
    return datetime.datetime.now(datetime.timezone.utc).strftime(STAMP_FORMAT)


def cmd_fold(args):
    with open(args.raw, encoding="utf-8") as f:
        raw = json.load(f)
    doc = fold(raw, args.channel, args.orca_version, args.commit, args.tag)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(dumps(doc))
    current = read_document(args.current) if args.current else None
    print("data_hash=%s" % doc["source"]["data_hash"])
    print("changed=%s" % ("true" if changed(doc, current) else "false"))
    return 0


def cmd_stamp(args):
    with open(args.input, encoding="utf-8") as f:
        doc = json.load(f)
    stamped = stamp(doc, args.recorded, args.now or utc_minute())
    text = dumps(stamped)
    data = gzip_bytes(text) if args.out.endswith(".gz") else text.encode("utf-8")
    with open(args.out, "wb") as f:
        f.write(data)
    print("version=%s" % stamped["version"])
    print("sha256=%s" % hashlib.sha256(data).hexdigest())
    return 0


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("fold", help="fold the validator's export into the published format")
    p.add_argument("--raw", required=True)
    p.add_argument("--channel", required=True, choices=CHANNELS)
    p.add_argument("--orca-version", required=True)
    p.add_argument("--commit", required=True)
    p.add_argument("--tag", default=None)
    p.add_argument("--current", default=None, help="the channel's current file, if there is one")
    p.add_argument("--out", required=True)
    p.set_defaults(func=cmd_fold)

    p = sub.add_parser("stamp", help="set the version and write the file a publish uploads")
    p.add_argument("--in", dest="input", required=True)
    p.add_argument("--recorded", default="", help="the version the release records for the channel")
    p.add_argument("--now", default="", help="the UTC minute, yyyymmddHHMM (default: now)")
    p.add_argument("--out", required=True, help="a .json.gz is gzipped, anything else is plain JSON")
    p.set_defaults(func=cmd_stamp)
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        return args.func(args)
    except LibraryError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
