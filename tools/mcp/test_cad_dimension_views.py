#!/usr/bin/env python3
"""Checks design_show_dimensions and sketch_show_dimension_names, the two view settings of the Design tab. Its design is
the test_cad_dimension_views entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_dimension_views.py

The replies and the history are read from the commands; what the view shows is read from the canvas, as pixels, and only
compared: the dimensions drawn over a plate make the view differ from the one without them, and hiding them brings it
back. Exits 0 when every check passes.
"""

import os
import struct
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import checks  # noqa: E402
import orca_mcp  # noqa: E402
from cad_gui import CadGui  # noqa: E402

gui = None  # the CadGui main() starts
OUT = None


def canvas_rows(name):
    """The upper three quarters of a canvas screenshot's rows as its PNG stores them, apart from the status line and
    the readout the canvas draws along its bottom: equal for two screenshots exactly when their pixels there are."""
    path = os.path.join(OUT, name + ".png")
    gui.client.call("window_screenshot", target="canvas", include_image=False, save_path=path, overwrite=True)
    with open(path, "rb") as f:
        data = f.read()
    pos, idat, width, height, channels = 8, b"", 0, 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
            channels = 3 if colour == 2 else 4
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    stride = width * channels + 1   # a filter byte, then the row
    return zlib.decompress(idat)[:stride * (height * 3 // 4)]


def depth():
    return gui.cad("design_describe")["undo_depth"]


def rung_dimensions():
    gui.new_design()
    gui.show_design()
    reply = gui.cad("design_show_dimensions", show=False)
    gui.check("with no body, hiding them succeeds with no quotes", reply["shown"] is False and reply["quotes"] == 0, reply)
    test = checks.Checks()
    test.refused("with no body, showing them is refused as a precondition", lambda: gui.cad("design_show_dimensions", show=True),
                 code="precondition")
    test.refused("a show that is not true or false is refused as an invalid argument",
                 lambda: gui.cad("design_show_dimensions", show=1), code="invalid_argument")
    gui.failures += len(test.failed)

    gui.cad("solid_extrude", width=20, height=20, distance=10)
    gui.show_design()
    steps = depth()
    plain = canvas_rows("plain")
    reply = gui.cad("design_show_dimensions", show=True)
    gui.check("showing them says so", reply["shown"] is True and reply["changed"] is True and reply["quotes"] >= 3, reply)
    gui.check("the view differs once they are drawn", canvas_rows("shown") != plain, "the two screenshots are equal")
    reply = gui.cad("design_show_dimensions", show=True)
    gui.check("showing them again changes nothing", reply["changed"] is False, reply)
    reply = gui.cad("design_show_dimensions", show=False)
    gui.check("hiding them says so", reply["shown"] is False and reply["changed"] is True, reply)
    gui.check("the view is as it was once they are hidden", canvas_rows("hidden") == plain, "the two screenshots differ")
    gui.check("the history has no step for any of it", depth() == steps, f"{steps} -> {depth()}")


def rung_names():
    gui.new_design()
    gui.show_design()
    gui.cad("sketch_create", plane="XY")
    gui.cad("sketch_draw", type="line", p0=[0, 0], p1=[20, 0])
    gui.cad("sketch_dimension", type="distance", refs=[{"entity": 0, "role": "p0"}, {"entity": 0, "role": "p1"}], value=20)
    gui.cad("sketch_finish")
    gui.cad("sketch_name_dimension", sketch=0, index=1, name="width")
    gui.cad("sketch_edit", sketch=0)
    gui.show_design()
    gui.cad("sketch_show_dimension_names", show=False)
    values = canvas_rows("values")
    reply = gui.cad("sketch_show_dimension_names", show=True)
    gui.check("names on: the reply counts one labelled dimension", reply["shown"] is True and reply["labelled"] == 1, reply)
    gui.check("the sketch's dimension reads differently once names are shown", canvas_rows("names") != values,
              "the two screenshots are equal")
    reply = gui.cad("sketch_show_dimension_names", show=False)
    gui.check("names off: changed, and the view is as it was", reply["changed"] is True and canvas_rows("values-again") == values, reply)
    gui.cancel()


RUNGS = {"dimensions": rung_dimensions, "names": rung_names}


def main():
    global gui, OUT
    OUT = os.environ.get("ORCA_DIM_OUT") or tempfile.mkdtemp(prefix="orca-mcp-dimviews-")
    gui = CadGui(orca_mcp.session_client()[0])
    gui.start()
    return gui.run(RUNGS, sys.argv[1:] or list(RUNGS))


if __name__ == "__main__":
    sys.exit(main())
