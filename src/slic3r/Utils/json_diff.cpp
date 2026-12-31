#include "json_diff.hpp"
#include "PayloadLogRedaction.hpp"

#include <algorithm>
#include <string>
#include <atomic>
#include <vector>
#include <utility>

#include "nlohmann/json.hpp"

#include <boost/log/trivial.hpp>

using json = nlohmann::json;

int json_diff::diff_objects(json const &in, json &out, json const &base)
{
    for (auto& el: in.items()) {
        if (el.value().empty()) {
            //BBL_LOG_INFO("json_c diff empty key: " << el.key());
            continue;
        }

        if (!base.contains(el.key()) ) {
            out[el.key()] = el.value();
            BOOST_LOG_TRIVIAL(trace) << "json_c diff new key: " << el.key()
                        << " type: "  << el.value().type_name()
                        << " value: " << Slic3r::redact_diagnostic_field_value(el.key(), el.value());

            continue;
        }

        if (el.value().type() != base[el.key()].type()) {
            out[el.key()] = el.value();
            BOOST_LOG_TRIVIAL(trace) << "json_c diff type changed"
                 << " key: " << el.key() << " value: " << Slic3r::redact_diagnostic_field_value(el.key(), el.value())
                 << " last value: " << Slic3r::redact_diagnostic_field_value(el.key(), base[el.key()]);
            continue;
        }


        if (el.value().is_object()) {
            json recur_out;
            int recur_ret = diff_objects(
                              el.value(), recur_out, base[el.key()]);
            if (recur_ret == 0) {
                out[el.key()] = recur_out;
            }
            continue;
        }

        if (el.value() != base[el.key()]) {
            out[el.key()] = el.value();
                BOOST_LOG_TRIVIAL(trace) << "json_c diff value changed"
                 << " key: " << el.key() << " value: " << Slic3r::redact_diagnostic_field_value(el.key(), el.value())
                 << " last value: " << Slic3r::redact_diagnostic_field_value(el.key(), base[el.key()]);
            continue;
        }
    }

    if (out.empty())
        return 1;

    return 0;
}

int json_diff::all2diff_base_reset(json const &base)
{
    BOOST_LOG_TRIVIAL(trace) << "all2diff_base_reset";
    all2diff_base = base;
    return 0;
}

int json_diff::all2diff(json const &in, json &out)
{
    int ret = 0;
    if (all2diff_base.empty()) {
        all2diff_base = in;
        out = in;
        BOOST_LOG_TRIVIAL(trace) << "json_c diff base reinit";
        return 0;
    }

    ret = diff_objects(in, out, all2diff_base);
    if (ret != 0) {
        BOOST_LOG_TRIVIAL(trace) << "json_c diff no new info";
    }
    all2diff_base = in;
    return 0;
}

int json_diff::restore_objects(json const &in, json &out, json const &base)
{
    json jout;

    for (auto& el: base.items()) {
        /*element not in input json,
          use base element to restore*/
        if (!in.contains(el.key()) ) {
            out[el.key()] = el.value();
            /*
            BBL_LOG_INFO("json_c restore compressed key " << el.key()
                        << " type: "  << el.value().type_name()
                        << " value: " << el.value());
            */
            continue;
        }

        /*element in both base and input, but json type changed
           use input to restore*/
        if (el.value().type() != in[el.key()].type() ){
            out[el.key()] = in[el.key()];
            BOOST_LOG_TRIVIAL(trace) << "json_c restore type changed"
                  << " key: " << el.key() << " value: "
                  << Slic3r::redact_diagnostic_field_value(el.key(), in[el.key()])
                  << " last value: " << Slic3r::redact_diagnostic_field_value(el.key(), el.value());
            continue;
        }

        /*element in both base and input, it is a object
          recursive until basic type*/
        if (el.value().is_object()) {
            json recur_out;
            int recur_ret = restore_objects(
                              in[el.key()], recur_out, el.value());
            if (recur_ret == 0) {
                out[el.key()] = recur_out;
            }
            continue;
        }

        /*element in both base and input, but value changed
          use input to restore*/
        if (el.value() != in[el.key()]) {
            out[el.key()] = in[el.key()];
            continue;
        }
        /*element in both base and input,value is same
          use base to restore*/
        out[el.key()] = el.value();
    }

    if (out.empty())
        return  -1;

    return 0;
}

int json_diff::restore_append_objects(json const &in, json &out)
{
    /*a new element comming, but be recoreded in base
      need be added to output*/
    for (auto& el: in.items()) {

        if (!out.contains(el.key()) ) {
            BOOST_LOG_TRIVIAL(trace) << "json_c append new " << el.key()
                        << " type: "  << el.value().type_name()
                        << " value: " << Slic3r::redact_diagnostic_field_value(el.key(), el.value());
            out[el.key()] = el.value();
            continue;
        }

        if (el.value().is_object()) {
            int recur_ret =
                     restore_append_objects(el.value(), out[el.key()]);
            if (recur_ret != 0) {
                BOOST_LOG_TRIVIAL(trace) << "json_c append obj failed"
                                 << " key: " << el.key()
                                 << " value: " << Slic3r::redact_diagnostic_field_value(el.key(), el.value());
                return recur_ret;
            }
        }
    }
    return 0;
}

int json_diff::diff2all(json const &in, json &out, std::vector<std::string> const &print_keys_replaced_whole)
{
    const auto in_print = in.find("print");
    bool       carries_group = false;
    if (in_print != in.end() && in_print->is_object()) {
        carries_group = std::any_of(print_keys_replaced_whole.begin(), print_keys_replaced_whole.end(),
                                    [&in_print](const std::string &key) { return in_print->contains(key); });
    }
    const auto erase_print_group = [&print_keys_replaced_whole](json &document) {
        if (!document.is_object())
            return;
        auto print_it = document.find("print");
        if (print_it == document.end() || !print_it->is_object())
            return;
        for (const std::string &key : print_keys_replaced_whole)
            print_it->erase(key);
    };

    json effective_base = diff2all_base;
    json live_base      = report_base;
    if (carries_group) {
        erase_print_group(effective_base);
        erase_print_group(live_base);
    }

    if (effective_base.empty() || live_base.empty()) {
        BOOST_LOG_TRIVIAL(trace) << "json_c restore base empty";
        decode_error_count++;
        return -1;
    }

    json next_effective;
    int  ret = restore_objects(in, next_effective, effective_base);
    if (ret < 0) {
        BOOST_LOG_TRIVIAL(trace) << "json_c restore failed";
        decode_error_count++;
        return ret;
    }
    restore_append_objects(in, next_effective);

    json next_live;
    if (restore_objects(in, next_live, live_base) < 0) {
        BOOST_LOG_TRIVIAL(trace) << "json_c restore failed";
        decode_error_count++;
        return -1;
    }
    restore_append_objects(in, next_live);

    out           = next_effective;
    diff2all_base = std::move(next_effective);
    report_base   = std::move(next_live);

    decode_error_count = 0;
    return 0;
}

void json_diff::compare_print(json &a, json &b)
{
    for (auto& e: a.items()) {
        if (!b.contains(e.key()) ) { BOOST_LOG_TRIVIAL(trace) << "json_c compare loss " << e.key()
                        << " type: "  << e.value().type_name();
        }
        if (e.value() != b[e.key()]) {
            BOOST_LOG_TRIVIAL(trace) << "json_c compare not equal: key: " << e.key()
                                 << " value: " << Slic3r::redact_diagnostic_field_value(e.key(), e.value());
            BOOST_LOG_TRIVIAL(trace) << "json_c compare vs value "
                                 << " vs value: " << Slic3r::redact_diagnostic_field_value(e.key(), b[e.key()]);

        }
    }
    return;
}

bool json_diff::is_need_request()
{
    if (decode_error_count > 5) {
        return true;
    }
    return false;
}

int json_diff::diff2all_base_reset(json &base)
{
    BOOST_LOG_TRIVIAL(trace) << "diff2all_base_reset";
    if (base.empty()) {
        report_base.clear();
        diff2all_base.clear();
        return 0;
    }
    report_base   = base;
    diff2all_base = base;
    return 0;
}
