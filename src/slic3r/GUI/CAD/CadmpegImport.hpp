#ifndef slic3r_GUI_CadmpegImport_hpp_
#define slic3r_GUI_CadmpegImport_hpp_

#include <TopoDS_Shape.hxx>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

// Native CAD files through the external `cadmpeg` CLI (github.com/cadmpeg/cadmpeg, Apache-2.0, clean-room native-CAD decoders). It
// is found through $ORCA_CADMPEG, then PATH; it is not bundled. Empty when it is not installed.
std::string cadmpeg_executable();

// Any CAD file -> top-level solids, for the Design tab's Import. STEP/STP go straight to GeometryEngine::read_step_solids; every
// other extension (SolidWorks .sldprt, Fusion .f3d, Inventor .ipt, CATIA .CATPart, FreeCAD .FCStd, Rhino .3dm, IGES, ACIS .sat...)
// is first converted to a temporary STEP by cadmpeg, so without it the result is empty and err says how to get it. cadmpeg decodes
// what it can: NX and Creo `.prt` carry no geometry yet. `warnings`, when given, gets the count of cadmpeg "[warning" findings
// (e.g. geometry it could not write); "" if none.
std::vector<TopoDS_Shape> read_cad_solids(const std::string& path, std::string& err, std::string* warnings = nullptr);

}} // namespace Slic3r::GUI

#endif
