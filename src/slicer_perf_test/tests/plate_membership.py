import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree
from zipfile import ZipFile


def run_export(project, output):
    output.mkdir()
    subprocess.run([sys.argv[1], str(project), "--resources", sys.argv[2], "--worker",
                    "--run-index", "1", "--preprocess-threads", "1", "--output-dir", str(output)], check=True)
    return json.loads((output / "result.json").read_bytes())


def check_export(report, expected_ids, converted):
    assert report["complete"], report
    assert report["printer"]["converted"] == converted, report["printer"]
    assert [p["loaded_instance_ids"] for p in report["plates"]] == expected_ids
    for plate in report["plates"]:
        assert plate["status"] == "ok" and Path(plate["gcode"]).stat().st_size > 0


def write_variant(fixture, path, labels, convert=False, third_party=False):
    with ZipFile(fixture) as src, ZipFile(path, "w") as dst:
        for entry in src.infolist():
            data = src.read(entry)
            if third_party and entry.filename == "3D/3dmodel.model":
                data = data.replace(b"Snapmaker_Orca-2.4.0", b"ThirdParty-2.4.0")
                data = data.replace(b'<item objectid="4"', b'<item objectid="2"')
            if convert and entry.filename == "Metadata/project_settings.config":
                settings = json.loads(data)
                del settings["printer_model"]
                data = json.dumps(settings).encode()
            if entry.filename == "Metadata/model_settings.config":
                config = ElementTree.fromstring(data)
                members = config.findall("plate/model_instance")
                assert len(members) == len(labels)
                for member, label in zip(members, labels):
                    original = member.find("metadata[@key='identify_id']")
                    if original is not None:
                        member.remove(original)
                    if label is not None:
                        ElementTree.SubElement(member, "metadata", key="identify_id", value=str(label))
                if third_party:
                    members[2].find("metadata[@key='object_id']").set("value", "2")
                    members[2].find("metadata[@key='instance_id']").set("value", "2")
                data = ElementTree.tostring(config)
            dst.writestr(entry, data)


if __name__ == "__main__":
    fixture = Path(__file__).with_name("missing_instance_ids.3mf")
    # Plate 1 has two copies of the same object (missing and zero IDs). Plate 2 reserves ID 1.
    with TemporaryDirectory() as temporary:
        root = Path(temporary)
        check_export(run_export(fixture, root / "native"), [[2, 3], [1]], converted=False)
        # Exercise membership during printer conversion as well. An explicit ID on the
        # second copy is present in the XML but absent from the native one-entry-per-object map.
        converted = root / "convert.3mf"
        write_variant(fixture, converted, [None, 42, 1], convert=True)
        check_export(run_export(converted, root / "converted"), [[2, 42], [1]], converted=True)

        # Third-party imports split the three copies into separate model objects.
        # The final copy sits on plate 2, so reversing two copies would select the wrong plate.
        external = root / "third-party.3mf"
        write_variant(fixture, external, [None, 42, 1], third_party=True)
        check_export(run_export(external, root / "external"), [[2, 42], [1]], converted=False)

        conflict = root / "duplicate.3mf"
        write_variant(fixture, conflict, [7, 7, None])
        report = run_export(conflict, root / "duplicate")
        assert not report["complete"], report
        first, second = report["plates"]
        assert first["status"] == "skipped" and "Duplicate instance membership" in first["error"], first
        assert second["status"] == "ok" and second["loaded_instance_ids"] == [1], second
        assert Path(second["gcode"]).stat().st_size > 0
