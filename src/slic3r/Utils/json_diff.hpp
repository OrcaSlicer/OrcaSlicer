#ifndef __JSON_DIFF_HPP
#define __JSON_DIFF_HPP

#include <string>
#include <atomic>
#include <vector>

#include "nlohmann/json.hpp"

class json_diff
{
private:
    // Live report state: the latest full snapshot with every accepted diff since.
    nlohmann::json report_base;

    nlohmann::json diff2all_base;
    nlohmann::json all2diff_base;
    int  decode_error_count = 0;

    int  diff_objects(nlohmann::json const &in, nlohmann::json &out, nlohmann::json const &base);
    int  restore_objects(nlohmann::json const &in, nlohmann::json &out, nlohmann::json const &base);
    int  restore_append_objects(nlohmann::json const &in, nlohmann::json &out);

public:
    int all2diff(nlohmann::json const &in, nlohmann::json &out);
    // Merges the diff `in` into the stored copy and writes the result to `out`. When the diff's
    // print object carries any of `print_keys_replaced_whole`, each of those keys is first dropped
    // from the stored copy, so the diff replaces them whole and a key it leaves out is gone.
    int  diff2all(nlohmann::json const &in, nlohmann::json &out, std::vector<std::string> const &print_keys_replaced_whole = {});
    int  all2diff_base_reset(nlohmann::json const &base);
    int  diff2all_base_reset(nlohmann::json &base);
    // The stored copy diffs are merged into: the latest full snapshot with every diff since.
    const nlohmann::json& merged() const { return diff2all_base; }
    bool has_status_base() const { return !diff2all_base.empty(); }
    void compare_print(nlohmann::json &a, nlohmann::json &b);

    bool is_need_request();
};
#endif // __JSON_DIFF_HPP
