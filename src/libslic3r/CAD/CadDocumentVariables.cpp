#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include <locale>
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include "libslic3r/CAD/SketchSolver.hpp"
#include <functional>
#include <exception>
#include <cmath>
#include <cctype>
#include <math.h>
#include <map>
#include <set>
#include <stdexcept>
#include <algorithm>
#include <sstream>
#include <string>
#include <vector>
#include <utility>
#include <cstdlib>

namespace Slic3r {

// ---- expression evaluator (file-local) -------------------------------------
// ponytail: self-contained shunting-yard arithmetic + function set for
// parametric dimension expressions. Extend the function table if needed.

// Built-in names an expression may use besides variables. Units convert a literal to the field's own unit (lengths mm,
// angles degrees): `10 cm` is 100, `2 in` is 50.8, `1 rad` is 57.29...; there is no dimension checking.
static const std::map<std::string, double>& expr_units()
{
    static const std::map<std::string, double> u = {
        {"mm", 1.0}, {"cm", 10.0}, {"m", 1000.0}, {"in", 25.4}, {"ft", 304.8}, {"um", 0.001},
        {"deg", 1.0}, {"rad", 180.0 / M_PI}};
    return u;
}
// Function name -> arity.
static const std::map<std::string, int>& expr_functions()
{
    static const std::map<std::string, int> f = {
        {"sqrt", 1}, {"abs", 1}, {"sin", 1}, {"cos", 1}, {"tan", 1}, {"deg", 1}, {"rad", 1}, {"asin", 1}, {"acos", 1}, {"atan", 1},
        {"floor", 1}, {"ceil", 1}, {"round", 1}, {"trunc", 1}, {"exp", 1}, {"ln", 1}, {"log", 1}, {"log10", 1}, {"sign", 1},
        {"min", 2}, {"max", 2}, {"atan2", 2}, {"mod", 2}, {"pow", 2}, {"hypot", 2}};
    return f;
}
static bool expr_builtin(const std::string& id) { return id == "pi" || expr_functions().count(id) || expr_units().count(id); }

// Evaluate an arithmetic expression to a double. Supports + - * /, parentheses,
// unary minus, decimal literals, and identifiers resolved via `vars`. Functions:
// sqrt, abs, sin, cos, tan, min, max, deg, rad, and the constant `pi`.
// ANGLES ARE DEGREES — every angle field in a feature is, so sin(30) is 0.5. `pi` is the number
// (for 2 * pi * r); to use it as an angle convert it: sin(deg(pi / 2)) = 1. deg() turns radians
// into degrees and rad() degrees into radians.
// Throws std::runtime_error on any parse or lookup error, div-by-zero, bad arity.
static double eval_expr(const std::string& src, const std::map<std::string, double>& vars)
{
    struct Token {
        enum Type { Num, Id, Op, LParen, RParen, Comma };
        Type type;
        std::string val;
        double num{0};
    };
    // precedence: 0=paren/comma, 1=+-, 2=*/, 3=unary-minus, 4=function
    auto prec = [](char op, bool unary) -> int {
        if (unary && op == 'u') return 3;
        if (op == '+' || op == '-') return 1;
        if (op == '*' || op == '/') return 2;
        if (op == '(' || op == ')' || op == ',') return 0;
        return 0;
    };
    auto is_op = [](char c) { return c == '+' || c == '-' || c == '*' || c == '/'; };

    // ---- tokenise ----
    std::vector<Token> tokens;
    size_t i = 0;
    bool prev_was_val = false; // tracked for unary-minus detection
    while (i < src.size()) {
        char c = src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        if (c == '(') { tokens.push_back({Token::LParen, "("}); ++i; prev_was_val = false; continue; }
        if (c == ')') { tokens.push_back({Token::RParen, ")"}); ++i; prev_was_val = true; continue; }
        if (c == ',') { tokens.push_back({Token::Comma, ","}); ++i; prev_was_val = false; continue; }
        if (isdigit(c) || c == '.') {
            size_t start = i;
            while (i < src.size() && (isdigit(src[i]) || src[i] == '.')) ++i;
            Token t{Token::Num, src.substr(start, i - start)};
            // The classic locale: under it_IT "3.6" would parse as 3 with std::stod. A literal that is not entirely a number
            // (`1.2.3`) is an error, never a silent truncation.
            std::istringstream ns(t.val);
            ns.imbue(std::locale::classic());
            ns >> t.num;
            if (ns.fail() || ns.peek() != std::char_traits<char>::eof()) throw std::runtime_error("bad number '" + t.val + "'");
            tokens.push_back(t);
            prev_was_val = true;
            continue;
        }
        if (isalpha(c) || c == '_') {
            size_t start = i;
            while (i < src.size() && (isalnum(src[i]) || src[i] == '_')) ++i;
            std::string id = src.substr(start, i - start);
            size_t nx = i;
            while (nx < src.size() && (src[nx] == ' ' || src[nx] == '\t')) ++nx;
            const bool call = nx < src.size() && src[nx] == '(';
            auto un = expr_units().find(id);
            if (!tokens.empty() && tokens.back().type == Token::Num && prev_was_val && !call && un != expr_units().end()) {
                tokens.push_back({Token::Op, "*"});   // `10 mm` = 10 * 1, `2 in` = 2 * 25.4
                Token f{Token::Num, "", un->second};
                tokens.push_back(f);
                prev_was_val = true;
                continue;
            }
            tokens.push_back({Token::Id, id});
            prev_was_val = true;
            continue;
        }
        if (is_op(c)) {
            // unary minus detection
            if (c == '-' && !prev_was_val) {
                tokens.push_back({Token::Op, "u"});
            } else {
                tokens.push_back({Token::Op, std::string(1, c)});
            }
            ++i;
            prev_was_val = false;
            continue;
        }
        throw std::runtime_error(_u8L("bad character in expression"));
    }

    // ---- shunting-yard: infix -> RPN ----
    std::vector<Token> rpn;
    std::vector<Token> stack;
    auto flush_paren = [&]() {
        while (!stack.empty() && stack.back().type != Token::LParen) {
            rpn.push_back(stack.back()); stack.pop_back();
        }
        if (stack.empty()) throw std::runtime_error(_u8L("mismatched parentheses"));
        stack.pop_back(); // discard '('
#if 0
        // If the '(' belonged to a function call, push the function name
        // (ponytail: we track this via the Id token on top of the op stack
        // BEFORE the '(' was pushed; after flush we check if the previous
        // token was a function-call Id).
#endif
        if (!stack.empty() && stack.back().type == Token::Id) {
            rpn.push_back(stack.back()); stack.pop_back();
        }
    };

    for (size_t j = 0; j < tokens.size(); ++j) {
        const Token& t = tokens[j];
        if (t.type == Token::Num) {
            rpn.push_back(t);
        } else if (t.type == Token::Id) {
            // function call if the next token is '('
            if (j + 1 < tokens.size() && tokens[j + 1].type == Token::LParen) {
                stack.push_back(t);
            } else {
                // identifier — resolve now
                double v;
                if (t.val == "pi") v = M_PI;
                else {
                    auto it = vars.find(t.val);
                    if (it == vars.end())
                        throw std::runtime_error(format(_u8L("unknown identifier: %1%"), t.val));
                    v = it->second;
                }
                rpn.push_back({Token::Num, "", v});
            }
        } else if (t.type == Token::Op) {
            int p = prec(t.val[0], t.val == "u");
            while (!stack.empty()) {
                const Token& top = stack.back();
                if (top.type != Token::Op && top.type != Token::Id) break;
                int tp = prec(top.val[0], top.val == "u");
                if (tp < 4 && p <= tp) {
                    rpn.push_back(top); stack.pop_back();
                } else break;
            }
            stack.push_back(t);
        } else if (t.type == Token::LParen) {
            stack.push_back(t);
        } else if (t.type == Token::RParen) {
            flush_paren();
        } else if (t.type == Token::Comma) {
            while (!stack.empty() && stack.back().type != Token::LParen) {
                rpn.push_back(stack.back()); stack.pop_back();
            }
            // , is a no-op separator — just stay inside the paren
        }
    }
    while (!stack.empty()) {
        if (stack.back().type == Token::LParen || stack.back().type == Token::RParen)
            throw std::runtime_error(_u8L("mismatched parentheses"));
        rpn.push_back(stack.back()); stack.pop_back();
    }

    // ---- evaluate RPN ----
    std::vector<double> vs;
    for (const Token& t : rpn) {
        if (t.type == Token::Num) {
            vs.push_back(t.num);
        } else if (t.type == Token::Op) {
            if (t.val == "u") {
                if (vs.empty()) throw std::runtime_error(_u8L("missing operand for unary minus"));
                vs.back() = -vs.back();
            } else {
                if (vs.size() < 2) throw std::runtime_error(format(_u8L("not enough operands for '%1%'"), t.val));
                double b = vs.back(); vs.pop_back();
                double a = vs.back(); vs.pop_back();
                if (t.val == "+") vs.push_back(a + b);
                else if (t.val == "-") vs.push_back(a - b);
                else if (t.val == "*") vs.push_back(a * b);
                else if (t.val == "/") { if (b == 0) throw std::runtime_error(_u8L("division by zero")); vs.push_back(a / b); }
            }
        } else if (t.type == Token::Id) {
            // function call (already on RPN via shunting-yard)
            auto call_fn = [&](const std::string& name, int arity) {
                if ((int)vs.size() < arity)
                    throw std::runtime_error(format(_u8L("not enough arguments for %1%()"), name));
                if (name == "sqrt") { double a = vs.back(); vs.pop_back(); vs.push_back(std::sqrt(a)); }
                else if (name == "abs") { double a = vs.back(); vs.pop_back(); vs.push_back(std::abs(a)); }
                else if (name == "sin") { double a = vs.back(); vs.pop_back(); vs.push_back(std::sin(a * M_PI / 180.0)); }
                else if (name == "cos") { double a = vs.back(); vs.pop_back(); vs.push_back(std::cos(a * M_PI / 180.0)); }
                else if (name == "tan") { double a = vs.back(); vs.pop_back(); vs.push_back(std::tan(a * M_PI / 180.0)); }
                else if (name == "deg") { double a = vs.back(); vs.pop_back(); vs.push_back(a * 180.0 / M_PI); }
                else if (name == "rad") { double a = vs.back(); vs.pop_back(); vs.push_back(a * M_PI / 180.0); }
                else if (name == "asin") { double a = vs.back(); vs.pop_back(); vs.push_back(std::asin(a) * 180.0 / M_PI); }   // angles are degrees
                else if (name == "acos") { double a = vs.back(); vs.pop_back(); vs.push_back(std::acos(a) * 180.0 / M_PI); }
                else if (name == "atan") { double a = vs.back(); vs.pop_back(); vs.push_back(std::atan(a) * 180.0 / M_PI); }
                else if (name == "floor") { double a = vs.back(); vs.pop_back(); vs.push_back(std::floor(a)); }
                else if (name == "ceil")  { double a = vs.back(); vs.pop_back(); vs.push_back(std::ceil(a)); }
                else if (name == "round") { double a = vs.back(); vs.pop_back(); vs.push_back(std::round(a)); }
                else if (name == "trunc") { double a = vs.back(); vs.pop_back(); vs.push_back(std::trunc(a)); }
                else if (name == "exp")   { double a = vs.back(); vs.pop_back(); vs.push_back(std::exp(a)); }
                else if (name == "ln")    { double a = vs.back(); vs.pop_back(); if (a <= 0) throw std::runtime_error(_u8L("ln of a non-positive number")); vs.push_back(std::log(a)); }
                else if (name == "log" || name == "log10") { double a = vs.back(); vs.pop_back(); if (a <= 0) throw std::runtime_error(_u8L("log of a non-positive number")); vs.push_back(std::log10(a)); }
                else if (name == "sign")  { double a = vs.back(); vs.pop_back(); vs.push_back(a > 0 ? 1.0 : a < 0 ? -1.0 : 0.0); }
                else if (name == "min") { double b = vs.back(); vs.pop_back(); double a = vs.back(); vs.pop_back(); vs.push_back(std::min(a, b)); }
                else if (name == "max") { double b = vs.back(); vs.pop_back(); double a = vs.back(); vs.pop_back(); vs.push_back(std::max(a, b)); }
                else if (name == "atan2") { double b = vs.back(); vs.pop_back(); double a = vs.back(); vs.pop_back(); vs.push_back(std::atan2(a, b) * 180.0 / M_PI); }   // atan2(y, x)
                else if (name == "mod")   { double b = vs.back(); vs.pop_back(); double a = vs.back(); vs.pop_back(); if (b == 0) throw std::runtime_error(_u8L("division by zero")); vs.push_back(std::fmod(a, b)); }
                else if (name == "pow")   { double b = vs.back(); vs.pop_back(); double a = vs.back(); vs.pop_back(); vs.push_back(std::pow(a, b)); }
                else if (name == "hypot") { double b = vs.back(); vs.pop_back(); double a = vs.back(); vs.pop_back(); vs.push_back(std::hypot(a, b)); }
                else throw std::runtime_error(format(_u8L("unknown function: %1%"), name));
            };
            auto fn = expr_functions().find(t.val);
            if (fn == expr_functions().end()) throw std::runtime_error(format(_u8L("unknown function: %1%"), t.val));
            call_fn(t.val, fn->second);
        }
    }
    if (vs.size() != 1) throw std::runtime_error(_u8L("invalid expression"));
    return vs[0];
}

// Topologically evaluate `variables` (name -> expression) into name -> value.
// An expression may reference other variables; resolution is recursive with a
// visiting set. Throws std::runtime_error("variable cycle: ...") on a dependency
// cycle, or propagates eval_expr errors.
static std::map<std::string, double>
evaluate_variables(const std::map<std::string, std::string>& variables)
{
    std::map<std::string, double> done;
    std::set<std::string> visiting;

    std::function<double(const std::string&)> resolve = [&](const std::string& name) -> double {
        auto itd = done.find(name);
        if (itd != done.end()) return itd->second;
        if (visiting.count(name)) throw std::runtime_error(format(_u8L("variable cycle: %1%"), name));
        auto itv = variables.find(name);
        if (itv == variables.end()) throw std::runtime_error(format(_u8L("unknown identifier: %1%"), name));
        visiting.insert(name);
        // pre-resolve every identifier `name` references: scan for identifiers in
        // its expression, resolve them first, then eval with the populated map.
        // ponytail: simplest correct approach — depth-first with visited tracking.
        std::map<std::string, double> scope = done; // start with already-resolved
        // Add any variable name found in the expression to scope (resolve recursively)
        const std::string& expr = itv->second;
        for (size_t i = 0; i < expr.size(); ) {
            char c = expr[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
            if (isalpha(c) || c == '_') {
                size_t start = i;
                while (i < expr.size() && (isalnum(expr[i]) || expr[i] == '_')) ++i;
                std::string id = expr.substr(start, i - start);
                // skip "pi" and function names — they're built-ins, not variables
                if (expr_builtin(id)) continue;   // pi, functions and units are not variables
                if (!variables.count(id)) throw std::runtime_error(format(_u8L("unknown identifier: %1%"), id));
                scope[id] = resolve(id);
                continue;
            }
            ++i;
        }
        double val = eval_expr(expr, scope);
        visiting.erase(name);
        done[name] = val;
        return val;
    };

    for (const auto& [k, _] : variables) resolve(k);
    return done;
}

// The numeric CadFeature fields an expression can drive: the one allow-list behind set_numeric_field, is_bindable_field and
// CadDocument::bindable_fields, so they cannot disagree.
// Alphabetical. thread_diameter (written as a radius), pattern_count (an int) and dim:<N> (a sketch dimension) are
// special-cased in set_numeric_field.
static const struct { const char* name; double CadFeature::* member; } kBindable[] = {
    {"bool_tolerance", &CadFeature::bool_tolerance},
    {"cut_offset", &CadFeature::cut_offset},
    {"distance", &CadFeature::distance},
    {"distance2", &CadFeature::distance2},
    {"draft_angle", &CadFeature::draft_angle},
    {"dressup_size", &CadFeature::dressup_size},
    {"height", &CadFeature::height},
    {"helix_height", &CadFeature::helix_height},
    {"helix_pitch", &CadFeature::helix_pitch},
    {"helix_radius", &CadFeature::helix_radius},
    {"helix_taper_deg", &CadFeature::helix_taper_deg},
    {"hole_cbore_diameter", &CadFeature::hole_cbore_diameter},
    {"hole_cbore_depth", &CadFeature::hole_cbore_depth},
    {"hole_csink_angle", &CadFeature::hole_csink_angle},
    {"hole_csink_diameter", &CadFeature::hole_csink_diameter},
    {"hole_depth", &CadFeature::hole_depth},
    {"hole_diameter", &CadFeature::hole_diameter},
    {"hole_x", &CadFeature::hole_x},
    {"hole_y", &CadFeature::hole_y},
    {"import_scale_x", &CadFeature::import_scale_x},
    {"import_scale_y", &CadFeature::import_scale_y},
    {"mate_angle", &CadFeature::mate_angle},
    {"mate_offset", &CadFeature::mate_offset},
    {"pattern_angle", &CadFeature::pattern_angle},
    {"pattern_spacing", &CadFeature::pattern_spacing},
    {"pattern_spacing2", &CadFeature::pattern_spacing2},
    {"plane_angle_tilt", &CadFeature::plane_angle_tilt},
    {"plane_offset", &CadFeature::plane_offset},
    {"plane_u_size", &CadFeature::plane_u_size},
    {"plane_v_size", &CadFeature::plane_v_size},
    {"radius", &CadFeature::radius},
    {"revolve_angle", &CadFeature::revolve_angle},
    {"rib_depth", &CadFeature::rib_depth},
    {"rib_thickness", &CadFeature::rib_thickness},
    {"shell_thickness", &CadFeature::shell_thickness},
    {"sm_angle", &CadFeature::sm_angle},
    {"sm_gap", &CadFeature::sm_gap},
    {"sm_k", &CadFeature::sm_k},
    {"sm_radius", &CadFeature::sm_radius},
    {"sm_thickness", &CadFeature::sm_thickness},
    {"taper_deg", &CadFeature::taper_deg},
    {"thicken_thickness", &CadFeature::thicken_thickness},
    {"thin_in", &CadFeature::thin_in},
    {"thin_out", &CadFeature::thin_out},
    {"thread_depth", &CadFeature::thread_depth},
    {"thread_height", &CadFeature::thread_height},
    {"thread_pitch", &CadFeature::thread_pitch},
    {"thread_radius", &CadFeature::thread_radius},
    {"thread_x", &CadFeature::thread_x},
    {"thread_y", &CadFeature::thread_y},
    {"width", &CadFeature::width},
    {"wp_amplitude", &CadFeature::wp_amplitude},
    {"wp_base_h", &CadFeature::wp_base_h},
    {"wp_depth", &CadFeature::wp_depth},
    {"wp_ear_h", &CadFeature::wp_ear_h},
    {"wp_ear_r", &CadFeature::wp_ear_r},
    {"wp_mouth", &CadFeature::wp_mouth},
    {"wp_pitch", &CadFeature::wp_pitch},
    {"wp_post", &CadFeature::wp_post},
    {"wp_ramp", &CadFeature::wp_ramp},
    {"wp_rx", &CadFeature::wp_rx},
    {"wp_ry", &CadFeature::wp_ry},
    {"wp_taper", &CadFeature::wp_taper},
    {"wp_top_h", &CadFeature::wp_top_h},
    {"wp_wavelength", &CadFeature::wp_wavelength},
    {"xf_angle_deg", &CadFeature::xf_angle_deg},
    {"xf_scale", &CadFeature::xf_scale},
};

// The allow-list is the geometric dimensions a variable realistically drives.
void CadDocument::set_numeric_field(CadFeature& f, const std::string& field, double value)
{
    if (field.rfind("dim:", 0) == 0) {   // a sketch dimension: the value of entity_constraints[N]; the sketch is re-solved afterwards
        const int k = std::atoi(field.c_str() + 4);
        if (k < 0 || k >= int(f.entity_constraints.size())) throw std::runtime_error(format(_u8L("no sketch dimension %1%"), field));
        // Expressions work in degrees; an angle constraint stores radians (SketchSolver converts back).
        auto& c = f.entity_constraints[k];
        c.value = c.type == SketchConstraintType::Angle ? value * M_PI / 180.0 : value;
        return;
    }
    for (const auto& b : kBindable)
        if (field == b.name) { f.*(b.member) = value; return; }
    // The Thread card shows a DIAMETER (the size a thread is named by: M6, 1/4"), so that is
    // the name it offers for binding; thread_radius stays for recipes that already use it.
    if (field == "thread_diameter")   { f.thread_radius = 0.5 * value; return; }
    if (field == "pattern_count")     { f.pattern_count = (int)std::lround(value); return; }
    if (field == "pattern_count2")    { f.pattern_count2 = std::clamp((int)std::lround(value), 1, 500); return; }
    throw std::runtime_error(format(_u8L("unknown parameter: %1%"), field));
}

std::vector<std::string> CadDocument::bindable_fields()
{
    std::vector<std::string> out;
    for (const auto& b : kBindable) out.push_back(b.name);
    out.push_back("pattern_count");
    out.push_back("pattern_count2");
    out.push_back("thread_diameter");
    std::sort(out.begin(), out.end());
    return out;
}

bool CadDocument::is_bindable_field(const std::string& field)
{
    if (field.rfind("dim:", 0) == 0) return field.size() > 4;
    CadFeature probe;
    try { set_numeric_field(probe, field, 0.0); return true; }
    catch (const std::exception&) { return false; }
}

std::map<std::string, double> CadDocument::variable_values(std::string& err) const
{
    try {
        return evaluate_variables(variables);
    } catch (const std::exception& e) {
        err = e.what();
        return {};
    }
}

void CadDocument::bind_expressions()
{
    std::map<std::string, double> varvals = evaluate_variables(variables);
    for (CadFeature& f : features) {
        bool dims = false;
        for (const auto& [field, e] : f.expr) {
            const double v = eval_expr(e, varvals);
            if (field.rfind("dim:", 0) == 0) {
                // Only a dimension whose value MOVED needs the sketch solved again: the entities already satisfy the others, and a solve
                // per sketch on every rebuild was a third of a cache-restored recompute.
                const int k = std::atoi(field.c_str() + 4);
                dims = dims || k < 0 || k >= int(f.entity_constraints.size())
                    || f.entity_constraints[size_t(k)].value != (f.entity_constraints[size_t(k)].type == SketchConstraintType::Angle ? v * M_PI / 180.0 : v);
            }
            set_numeric_field(f, field, v);
        }
        if (dims) {   // new dimension values: solve the sketch from where it is
            std::vector<SketchEntity> ents = f.entities;
            if (!solve_sketch_entities(ents, f.entity_constraints))
                throw std::runtime_error(format(_u8L("the dimension values conflict in sketch \"%1%\""), f.name));
            f.entities = std::move(ents);
        }
    }
    bind_sheet_rules();
}

// ---- variable housekeeping ---------------------------------------------------------------------------------------
static bool valid_variable_name(const std::string& n)
{
    if (n.empty() || !(std::isalpha(static_cast<unsigned char>(n[0])) || n[0] == '_')) return false;
    for (char ch : n) if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) return false;
    return !expr_builtin(n);
}

// `expr` with every identifier token equal to `from` replaced by `to`.
static std::string rename_identifier(const std::string& expr, const std::string& from, const std::string& to, bool& changed)
{
    std::string out;
    for (size_t i = 0; i < expr.size();) {
        const char ch = expr[i];
        if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
            size_t j = i;
            while (j < expr.size() && (std::isalnum(static_cast<unsigned char>(expr[j])) || expr[j] == '_')) ++j;
            const std::string id = expr.substr(i, j - i);
            if (id == from) { out += to; changed = true; } else out += id;
            i = j;
        } else if (std::isdigit(static_cast<unsigned char>(ch)) || ch == '.') {   // a number, so `2e` or `10mm` is not an identifier
            size_t j = i;
            while (j < expr.size() && (std::isdigit(static_cast<unsigned char>(expr[j])) || expr[j] == '.')) ++j;
            out += expr.substr(i, j - i);
            i = j;
        } else { out += ch; ++i; }
    }
    return out;
}

bool CadDocument::rename_variable(const std::string& from, const std::string& to, std::string& err)
{
    err.clear();
    if (!variables.count(from)) { err = format(_u8L("no variable named \"%1%\""), from); return false; }
    if (!valid_variable_name(to)) { err = format(_u8L("\"%1%\" is not a valid variable name (letters, digits and _, not starting with a digit, not a built-in)"), to); return false; }
    if (from != to && variables.count(to)) { err = format(_u8L("a variable named \"%1%\" already exists"), to); return false; }
    bool unused = false;
    std::map<std::string, std::string> vs;
    for (const auto& [k, v] : variables) vs[k == from ? to : k] = rename_identifier(v, from, to, unused);
    variables = std::move(vs);
    for (CadFeature& f : features)
        for (auto& [field, e] : f.expr) e = rename_identifier(e, from, to, unused);
    return true;
}

} // namespace Slic3r
