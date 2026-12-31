#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Point.hpp"
#include <array>
#include <cstddef>
#include <exception>
#include <cstdint>
#include <cereal/cereal.hpp>
#include <cereal/details/helpers.hpp>
#include <BRep_Builder.hxx>
#include <map>
#include <sstream>
#include <cereal/archives/binary.hpp>
#include <cereal/types/array.hpp>
#include <BRepTools.hxx>
#include <TopTools_FormatVersion.hxx>
#include <string>
#include "libslic3r/Color.hpp"
#include "libslic3r/CAD/CadFeatureFields.hpp"

namespace Slic3r {

std::string brep_to_string(const TopoDS_Shape& s)
{
    if (s.IsNull()) return {};
    std::ostringstream oss;
    BRepTools::Write(s, oss);
    return oss.str();
}

std::string brep_key_text(const TopoDS_Shape& s)
{
    if (s.IsNull()) return {};
    std::ostringstream oss;
    BRepTools::Write(s, oss, false, false, TopTools_FormatVersion_CURRENT);
    // Meshing a face also clears its TShape's Checked flag (BRep_Builder::UpdateFace -> Modified): drop the flag line of every
    // entry in the TShapes section too (seven 0/1 digits on a line of their own).
    std::istringstream in(oss.str());
    std::string out, line;
    bool tshapes = false;
    while (std::getline(in, line)) {
        if (line.rfind("TShapes", 0) == 0) tshapes = true;
        if (tshapes && line.size() == 7 && line.find_first_not_of("01") == std::string::npos) continue;
        out += line; out += '\n';
    }
    return out;
}

TopoDS_Shape brep_from_string(const std::string& d)
{
    if (d.empty()) return {};
    std::istringstream iss(d);
    TopoDS_Shape s;
    BRep_Builder b;
    BRepTools::Read(s, iss, b);
    return s;
}

std::string CadDocument::serialize_recipe() const
{
    std::ostringstream oss;
    {
        cereal::BinaryOutputArchive ar(oss);
        uint32_t v = ORCA_CAD_RECIPE_VERSION;
        ar(v);
        uint32_t n = static_cast<uint32_t>(features.size());
        ar(n);
        for (const CadFeature& f : features) {
            std::ostringstream fos;
            {
                cereal::BinaryOutputArchive fa(fos);
                cad_save_feature(fa, f);
            }
            std::string fb = fos.str();
            uint32_t len = static_cast<uint32_t>(fb.size());
            ar(len);
            ar(cereal::binary_data(fb.data(), fb.size()));
        }
        std::ostringstream vos;
        {
            cereal::BinaryOutputArchive va(vos);
            va(variables);
        }
        std::string vb = vos.str();
        uint32_t vlen = static_cast<uint32_t>(vb.size());
        ar(vlen);
        ar(cereal::binary_data(vb.data(), vb.size()));
        // BODY NAMES, appended after the variables block. Bodies are not serialised — they are
        // recomputed — so a name the user gave one has nowhere else to live, and without this it
        // would survive a recompute (see the carry-over in recompute()) but not a save.
        //
        // APPENDED RATHER THAN VERSION-BUMPED, on purpose: a build that predates this block
        // reads features and variables, returns, and never looks at the trailing bytes, so its
        // projects still open here AND this build's projects still open there. A version bump
        // would have made every project written today unreadable by yesterday's build for the
        // sake of one optional field. Written as (index, name) pairs so an unnamed body costs
        // nothing.
        // A map, not a vector of pairs: cereal's map support is already included here and its
        // pair support is not, and one more include for one more field is not worth it.
        std::map<uint32_t, std::string> named;
        for (uint32_t i = 0; i < bodies.size(); ++i)
            if (bodies[i].has_user_name && !bodies[i].user_name.empty())
                named[i] = bodies[i].user_name;
        std::ostringstream bos;
        {
            cereal::BinaryOutputArchive ba(bos);
            ba(named);
        }
        std::string bb = bos.str();
        uint32_t blen = static_cast<uint32_t>(bb.size());
        ar(blen);
        ar(cereal::binary_data(bb.data(), bb.size()));
        // DOCUMENT EXTRAS, appended after the body names on the same terms (older builds stop
        // reading before it): the modeling origin, and the body colours, so a colour set with
        // the Color tool is saved with the project.
        std::map<uint32_t, std::array<float, 4>> colours;
        for (uint32_t i = 0; i < bodies.size(); ++i)
            if (bodies[i].has_color)
                colours[i] = { bodies[i].color.r(), bodies[i].color.g(), bodies[i].color.b(), bodies[i].color.a() };
        std::ostringstream xos;
        {
            cereal::BinaryOutputArchive xa(xos);
            xa(modeling_origin.x(), modeling_origin.y(), modeling_origin.z(), colours, auto_close_loops);
        }
        std::string xb = xos.str();
        uint32_t xlen = static_cast<uint32_t>(xb.size());
        ar(xlen);
        ar(cereal::binary_data(xb.data(), xb.size()));
        // HISTORY MARKER, appended on the same terms: where the user rolled the timeline back to (-1 = full history), so a
        // project reopens as it was left. Older builds stop reading before this block.
        std::ostringstream mos;
        {
            cereal::BinaryOutputArchive ma(mos);
            ma(int32_t(rollback_index));
        }
        std::string mb = mos.str();
        uint32_t mlen = static_cast<uint32_t>(mb.size());
        ar(mlen);
        ar(cereal::binary_data(mb.data(), mb.size()));
    }
    return oss.str();
}

bool CadDocument::deserialize_recipe(const std::string& blob)
{
    error.clear();
    try {
        std::istringstream iss(blob);
        cereal::BinaryInputArchive ar(iss);
        uint32_t v;
        ar(v);
        if (v > ORCA_CAD_RECIPE_VERSION) {
            error = format(_u8L("saved with a newer version of the Design tab (format v%1%, this build reads up to v%2%)"),
                           v, ORCA_CAD_RECIPE_VERSION);
            return false;
        }
        // The OUTER framing has been byte-identical since v5 (v6 advanced the stamp without touching
        // the bytes; v7 changed only what is inside each feature's length-prefixed stream: field groups
        // instead of one positional list), so every version from 5 up is read below. A future bump that
        // changes the outer framing must exclude itself there.
        static_assert(ORCA_CAD_RECIPE_VERSION <= 7,
                      "recipe version bumped: confirm the new version still uses the v5 outer framing");
        if (v >= 5) {
            // Framed path: every feature is a length-prefixed self-contained cereal stream, so
            // the same four lines handle BOTH directions of mismatch. Older file, newer build:
            // the sub-stream ends early, fa(f) throws, and the fields already assigned are kept
            // (cereal assigns sequentially, so a mid-list throw leaves the earlier fields set)
            // while the rest default. Newer file, older build: the sub-stream has MORE bytes
            // than this build knows how to read; it reads what it knows and simply stops, and
            // the outer stream is unaffected because the length prefix was consumed in full.
            features.clear();
            uint32_t count;
            ar(count);
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t len;
                ar(len);
                std::string buf(len, '\0');
                if (len > 0)
                    ar(cereal::binary_data(&buf[0], len));   // consume EXACTLY len bytes from the outer stream
                CadFeature f;
                try {
                    std::istringstream fs(buf);
                    cereal::BinaryInputArchive fa(fs);
                    if (v >= 7) cad_load_feature(fa, f);
                    else        fa(f);   // v5/v6: the old positional list, CadFeature::load
                } catch (...) {
                    // An OLDER file: the blob ran out before this build's field list did. Everything read
                    // so far is kept and the remaining fields stay at their defaults. Deliberately NOT an
                    // error — a field a project predates is not a corrupt project.
                }
                features.push_back(f);
            }
            variables.clear();
            uint32_t vlen;
            ar(vlen);
            std::string vbuf(vlen, '\0');
            if (vlen > 0)
                ar(cereal::binary_data(&vbuf[0], vlen));
            try {
                std::istringstream vs(vbuf);
                cereal::BinaryInputArchive va(vs);
                va(variables);
            } catch (...) {
                // Variables blob predates this build: keep what was read, default the rest.
            }
            // Body names, if this project carries them. A project written before the block
            // simply ends here, so the read throws and there are no names — not an error.
            std::map<uint32_t, std::string> named;
            try {
                uint32_t blen;
                ar(blen);
                std::string bbuf(blen, '\0');
                if (blen > 0)
                    ar(cereal::binary_data(&bbuf[0], blen));
                std::istringstream bs(bbuf);
                cereal::BinaryInputArchive ba(bs);
                ba(named);
            } catch (...) {
                named.clear();
            }
            // Document extras (origin, colours), when the project has them. The origin must be
            // in place BEFORE the rebuild: datum planes are resolved against it.
            std::map<uint32_t, std::array<float, 4>> colours;
            try {
                uint32_t xlen;
                ar(xlen);
                std::string xbuf(xlen, '\0');
                if (xlen > 0)
                    ar(cereal::binary_data(&xbuf[0], xlen));
                std::istringstream xs(xbuf);
                cereal::BinaryInputArchive xa(xs);
                double ox = 0, oy = 0, oz = 0;
                bool   weld = true;
                xa(ox, oy, oz, colours, weld);
                modeling_origin    = Vec3d(ox, oy, oz);
                origin_from_recipe = true;
                auto_close_loops   = weld;
            } catch (...) {
                colours.clear();   // older project: the caller's origin stands
            }
            int32_t marker = -1;   // history marker, when the project carries one
            try {
                uint32_t mlen;
                ar(mlen);
                std::string mbuf(mlen, '\0');
                if (mlen > 0)
                    ar(cereal::binary_data(&mbuf[0], mlen));
                std::istringstream ms(mbuf);
                cereal::BinaryInputArchive ma(ms);
                ma(marker);
            } catch (...) {
                marker = -1;
            }
            rollback_index = (marker >= 0 && marker < int32_t(features.size())) ? int(marker) : -1;
            // AFTER the rebuild, never before: recompute() replaces the bodies vector wholesale.
            const bool ok = recompute();
            for (const auto& kv : named)
                if (kv.first < bodies.size()) {
                    bodies[kv.first].has_user_name = true;
                    bodies[kv.first].user_name     = kv.second;
                }
            for (const auto& kv : colours)
                if (kv.first < bodies.size()) {
                    bodies[kv.first].has_color = true;
                    bodies[kv.first].color     = ColorRGBA(kv.second[0], kv.second[1], kv.second[2], kv.second[3]);
                }
            return ok;
        }
        if (v == 4) {
            // Pre-framing flat path: v4 projects keep opening, read with the FROZEN v4 field list
            // (CadFeature::load_flat_v4) so fields appended to the framed layout since cannot
            // shift every byte after them.
            cereal::size_type n = 0;
            ar(cereal::make_size_tag(n));
            features.assign(size_t(n), CadFeature{});
            for (CadFeature& f : features) f.load_flat_v4(ar);
            ar(variables);
            return recompute();
        }
        // v < 4: the field lists for v2/v3 no longer exist in this code, so those files
        // cannot be recovered here. This fix is for the future, not the past.
        error = format(_u8L("saved with an older version of the Design tab (format v%1%); this project cannot be opened by this build"), v);
        return false;
    } catch (const std::exception& e) {
        error = *e.what() ? format(_u8L("CAD data could not be read: %1%"), e.what())
                          : _u8L("CAD data could not be read");
        return false;
    } catch (...) {
        error = _u8L("CAD data could not be read");
        return false;
    }
}

} // namespace Slic3r
