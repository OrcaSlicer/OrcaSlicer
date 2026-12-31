#include "slic3r/Utils/NetworkTypes.hpp"
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_all.hpp>

#include <slic3r/Utils/BBLNetworkPlugin.hpp>
#include <slic3r/Utils/bambu_networking.hpp>

#include <cstring>
#include <new>
#include <string>

using namespace Slic3r;

namespace {

// Every field holds a value no other field of its type holds, except the flags, which are all set.
BBL::PrintParams filled_params()
{
    BBL::PrintParams p{};
    p.dev_id = "dev_id";
    p.task_name = "task_name";
    p.project_name = "project_name";
    p.preset_name = "preset_name";
    p.filename = "filename";
    p.config_filename = "config_filename";
    p.plate_index = 107;
    p.ftp_folder = "ftp_folder";
    p.ftp_file = "ftp_file";
    p.ftp_file_md5 = "ftp_file_md5";
    p.nozzle_mapping = "nozzle_mapping";
    p.ams_mapping = "ams_mapping";
    p.ams_mapping2 = "ams_mapping2";
    p.ams_mapping_info = "ams_mapping_info";
    p.nozzles_info = "nozzles_info";
    p.connection_type = "connection_type";
    p.comments = "comments";
    p.origin_profile_id = 118;
    p.stl_design_id = 119;
    p.origin_model_id = "origin_model_id";
    p.print_type = "print_type";
    p.dst_file = "dst_file";
    p.dev_name = "dev_name";
    p.dev_ip = "dev_ip";
    p.use_ssl_for_ftp = true;
    p.use_ssl_for_mqtt = true;
    p.username = "username";
    p.password = "password";
    p.task_bed_leveling = true;
    p.task_flow_cali = true;
    p.task_vibration_cali = true;
    p.task_layer_inspect = true;
    p.task_record_timelapse = true;
    p.task_timelapse_use_internal = true;
    p.task_use_ams = true;
    p.task_bed_type = "task_bed_type";
    p.extra_options = "extra_options";
    p.auto_bed_leveling = 138;
    p.auto_flow_cali = 139;
    p.auto_offset_cali = 140;
    p.extruder_cali_manual_mode = 141;
    p.task_ext_change_assist = true;
    p.try_emmc_print = true;
    p.svc_context = "svc_context";
    p.slicer_uid = "slicer_uid";
    p.queue_plate_id = "queue_plate_id";
    return p;
}

// Default-initialises T over set bytes, so a member without an initialiser stays set.
template<class T> struct OnSetBytes
{
    alignas(T) unsigned char bytes[sizeof(T)];
    T*                       value;

    OnSetBytes()
    {
        std::memset(bytes, 0xFF, sizeof(bytes));
        value = new (bytes) T;
    }
    ~OnSetBytes() { value->~T(); }
    OnSetBytes(const OnSetBytes&)            = delete;
    OnSetBytes& operator=(const OnSetBytes&) = delete;

    bool is_zero(const void* member, std::size_t size) const
    {
        const auto* first = static_cast<const unsigned char*>(member);
        for (std::size_t i = 0; i < size; ++i)
            if (first[i] != 0)
                return false;
        return true;
    }
};

#define CHECK_ZERO(holder, field) CHECK((holder).is_zero(&(holder).value->field, sizeof((holder).value->field)))

} // namespace

TEST_CASE("A default PrintParams has every flag off and no plate", "[BambuPrintParams]")
{
    const OnSetBytes<BBL::PrintParams> params;
    CHECK_ZERO(params, plate_index);
    CHECK_ZERO(params, use_ssl_for_ftp);
    CHECK_ZERO(params, use_ssl_for_mqtt);
    CHECK_ZERO(params, task_bed_leveling);
    CHECK_ZERO(params, task_flow_cali);
    CHECK_ZERO(params, task_vibration_cali);
    CHECK_ZERO(params, task_layer_inspect);
    CHECK_ZERO(params, task_record_timelapse);
    CHECK_ZERO(params, task_timelapse_use_internal);
    CHECK_ZERO(params, task_use_ams);
    CHECK_ZERO(params, task_ext_change_assist);
    CHECK_ZERO(params, try_emmc_print);
}

TEST_CASE("A default PrintParams_0203 has every flag off and no plate", "[BambuPrintParams]")
{
    const OnSetBytes<BBL::PrintParams_0203> params;
    CHECK_ZERO(params, plate_index);
    CHECK_ZERO(params, use_ssl_for_ftp);
    CHECK_ZERO(params, use_ssl_for_mqtt);
    CHECK_ZERO(params, task_bed_leveling);
    CHECK_ZERO(params, task_flow_cali);
    CHECK_ZERO(params, task_vibration_cali);
    CHECK_ZERO(params, task_layer_inspect);
    CHECK_ZERO(params, task_record_timelapse);
    CHECK_ZERO(params, task_use_ams);
    CHECK_ZERO(params, task_ext_change_assist);
    CHECK_ZERO(params, try_emmc_print);
}

TEST_CASE("A default PrintParams_Legacy has every flag off and no plate", "[BambuPrintParams]")
{
    const OnSetBytes<BBL::PrintParams_Legacy> params;
    CHECK_ZERO(params, plate_index);
    CHECK_ZERO(params, use_ssl_for_ftp);
    CHECK_ZERO(params, use_ssl_for_mqtt);
    CHECK_ZERO(params, task_bed_leveling);
    CHECK_ZERO(params, task_flow_cali);
    CHECK_ZERO(params, task_vibration_cali);
    CHECK_ZERO(params, task_layer_inspect);
    CHECK_ZERO(params, task_record_timelapse);
    CHECK_ZERO(params, task_use_ams);
}

TEST_CASE("The 02.03.00 print layout takes every field it has", "[BambuPrintParams]")
{
    const BBL::PrintParams expected = filled_params();
    BBL::PrintParams       source   = filled_params();
    const BBL::PrintParams_0203 converted = BBLNetworkPlugin::as_0203(source);
    CHECK(converted.dev_id == expected.dev_id);
    CHECK(converted.task_name == expected.task_name);
    CHECK(converted.project_name == expected.project_name);
    CHECK(converted.preset_name == expected.preset_name);
    CHECK(converted.filename == expected.filename);
    CHECK(converted.config_filename == expected.config_filename);
    CHECK(converted.plate_index == expected.plate_index);
    CHECK(converted.ftp_folder == expected.ftp_folder);
    CHECK(converted.ftp_file == expected.ftp_file);
    CHECK(converted.ftp_file_md5 == expected.ftp_file_md5);
    CHECK(converted.nozzle_mapping == expected.nozzle_mapping);
    CHECK(converted.ams_mapping == expected.ams_mapping);
    CHECK(converted.ams_mapping2 == expected.ams_mapping2);
    CHECK(converted.ams_mapping_info == expected.ams_mapping_info);
    CHECK(converted.nozzles_info == expected.nozzles_info);
    CHECK(converted.connection_type == expected.connection_type);
    CHECK(converted.comments == expected.comments);
    CHECK(converted.origin_profile_id == expected.origin_profile_id);
    CHECK(converted.stl_design_id == expected.stl_design_id);
    CHECK(converted.origin_model_id == expected.origin_model_id);
    CHECK(converted.print_type == expected.print_type);
    CHECK(converted.dst_file == expected.dst_file);
    CHECK(converted.dev_name == expected.dev_name);
    CHECK(converted.dev_ip == expected.dev_ip);
    CHECK(converted.use_ssl_for_ftp == expected.use_ssl_for_ftp);
    CHECK(converted.use_ssl_for_mqtt == expected.use_ssl_for_mqtt);
    CHECK(converted.username == expected.username);
    CHECK(converted.password == expected.password);
    CHECK(converted.task_bed_leveling == expected.task_bed_leveling);
    CHECK(converted.task_flow_cali == expected.task_flow_cali);
    CHECK(converted.task_vibration_cali == expected.task_vibration_cali);
    CHECK(converted.task_layer_inspect == expected.task_layer_inspect);
    CHECK(converted.task_record_timelapse == expected.task_record_timelapse);
    CHECK(converted.task_use_ams == expected.task_use_ams);
    CHECK(converted.task_bed_type == expected.task_bed_type);
    CHECK(converted.extra_options == expected.extra_options);
    CHECK(converted.auto_bed_leveling == expected.auto_bed_leveling);
    CHECK(converted.auto_flow_cali == expected.auto_flow_cali);
    CHECK(converted.auto_offset_cali == expected.auto_offset_cali);
    CHECK(converted.task_ext_change_assist == expected.task_ext_change_assist);
    CHECK(converted.try_emmc_print == expected.try_emmc_print);
}

TEST_CASE("The 01.10.01 print layout takes every field it has", "[BambuPrintParams]")
{
    const BBL::PrintParams expected = filled_params();
    BBL::PrintParams       source   = filled_params();
    const BBL::PrintParams_Legacy converted = BBLNetworkPlugin::as_legacy(source);
    CHECK(converted.dev_id == expected.dev_id);
    CHECK(converted.task_name == expected.task_name);
    CHECK(converted.project_name == expected.project_name);
    CHECK(converted.preset_name == expected.preset_name);
    CHECK(converted.filename == expected.filename);
    CHECK(converted.config_filename == expected.config_filename);
    CHECK(converted.plate_index == expected.plate_index);
    CHECK(converted.ftp_folder == expected.ftp_folder);
    CHECK(converted.ftp_file == expected.ftp_file);
    CHECK(converted.ftp_file_md5 == expected.ftp_file_md5);
    CHECK(converted.ams_mapping == expected.ams_mapping);
    CHECK(converted.ams_mapping_info == expected.ams_mapping_info);
    CHECK(converted.connection_type == expected.connection_type);
    CHECK(converted.comments == expected.comments);
    CHECK(converted.origin_profile_id == expected.origin_profile_id);
    CHECK(converted.stl_design_id == expected.stl_design_id);
    CHECK(converted.origin_model_id == expected.origin_model_id);
    CHECK(converted.print_type == expected.print_type);
    CHECK(converted.dst_file == expected.dst_file);
    CHECK(converted.dev_name == expected.dev_name);
    CHECK(converted.dev_ip == expected.dev_ip);
    CHECK(converted.use_ssl_for_ftp == expected.use_ssl_for_ftp);
    CHECK(converted.use_ssl_for_mqtt == expected.use_ssl_for_mqtt);
    CHECK(converted.username == expected.username);
    CHECK(converted.password == expected.password);
    CHECK(converted.task_bed_leveling == expected.task_bed_leveling);
    CHECK(converted.task_flow_cali == expected.task_flow_cali);
    CHECK(converted.task_vibration_cali == expected.task_vibration_cali);
    CHECK(converted.task_layer_inspect == expected.task_layer_inspect);
    CHECK(converted.task_record_timelapse == expected.task_record_timelapse);
    CHECK(converted.task_use_ams == expected.task_use_ams);
    CHECK(converted.task_bed_type == expected.task_bed_type);
    CHECK(converted.extra_options == expected.extra_options);
}

// The numbers are the plug-in's: a header update that changes or drops one has to be noticed.
TEST_CASE("The plug-in's result codes keep their numbers", "[BambuPrintParams]")
{
    STATIC_CHECK(BAMBU_NETWORK_SUCCESS == 0);
    STATIC_CHECK(BAMBU_NETWORK_ERR_INVALID_HANDLE == -1);
    STATIC_CHECK(BAMBU_NETWORK_ERR_CONNECT_FAILED == -2);
    STATIC_CHECK(BAMBU_NETWORK_ERR_DISCONNECT_FAILED == -3);
    STATIC_CHECK(BAMBU_NETWORK_ERR_SEND_MSG_FAILED == -4);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_FAILED == -5);
    STATIC_CHECK(BAMBU_NETWORK_ERR_UNBIND_FAILED == -6);
    STATIC_CHECK(BAMBU_NETWORK_ERR_REQUEST_SETTING_FAILED == -7);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PUT_SETTING_FAILED == -8);
    STATIC_CHECK(BAMBU_NETWORK_ERR_GET_SETTING_LIST_FAILED == -9);
    STATIC_CHECK(BAMBU_NETWORK_ERR_DEL_SETTING_FAILED == -10);
    STATIC_CHECK(BAMBU_NETWORK_ERR_GET_USER_PRINTINFO_FAILED == -11);
    STATIC_CHECK(BAMBU_NETWORK_ERR_QUERY_BIND_INFO_FAILED == -12);
    STATIC_CHECK(BAMBU_NETWORK_ERR_MODIFY_PRINTER_NAME_FAILED == -13);
    STATIC_CHECK(BAMBU_NETWORK_ERR_FILE_NOT_EXIST == -14);
    STATIC_CHECK(BAMBU_NETWORK_ERR_FILE_OVER_SIZE == -15);
    STATIC_CHECK(BAMBU_NETWORK_ERR_CHECK_MD5_FAILED == -16);
    STATIC_CHECK(BAMBU_NETWORK_ERR_TIMEOUT == -17);
    STATIC_CHECK(BAMBU_NETWORK_ERR_CANCELED == -18);
    STATIC_CHECK(BAMBU_NETWORK_ERR_INVALID_RESULT == -19);
    STATIC_CHECK(BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED == -20);
    STATIC_CHECK(BAMBU_NETWORK_ERR_GET_RATING_ID_FAILED == -21);
    STATIC_CHECK(BAMBU_NETWORK_ERR_OPEN_FILE_FAILED == -22);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PARSE_CONFIG_FAILED == -23);
    STATIC_CHECK(BAMBU_NETWORK_ERR_NO_CORRESPONDING_BUCKET == -24);
    STATIC_CHECK(BAMBU_NETWORK_ERR_GET_INSTANCE_ID_FAILED == -25);
    STATIC_CHECK(BAMBU_NETWORK_SIGNED_ERROR == -26);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_CREATE_SOCKET_FAILED == -1010);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_SOCKET_CONNECT_FAILED == -1020);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_PUBLISH_LOGIN_REQUEST == -1030);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_GET_PRINTER_TICKET_TIMEOUT == -1040);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_GET_CLOUD_TICKET_TIMEOUT == -1050);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_POST_TICKET_TO_CLOUD_FAILED == -1060);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_PARSE_LOGIN_REPORT_FAILED == -1070);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_ECODE_LOGIN_REPORT_FAILED == -1080);
    STATIC_CHECK(BAMBU_NETWORK_ERR_BIND_RECEIVE_LOGIN_REPORT_TIMEOUT == -1090);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_REQUEST_PROJECT_ID_FAILED == -2010);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_CHECK_MD5_FAILED == -2020);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_3MF_CONFIG_TO_OSS_FAILED == -2030);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_FILE_OVER_SIZE == -2040);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_PUT_NOTIFICATION_FAILED == -2050);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_GET_NOTIFICATION_TIMEOUT == -2060);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_GET_NOTIFICATION_FAILED == -2070);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_PATCH_PROJECT_FAILED == -2080);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_GET_MY_SETTING_FAILED == -2090);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_FILE_NOT_EXIST == -2100);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_3MF_TO_OSS_FAILED == -2110);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_POST_TASK_FAILED == -2120);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED == -2130);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_WR_GET_USER_UPLOAD_FAILED == -2140);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_REQUEST_PROJECT_ID_FAILED == -3010);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_CHECK_MD5_FAILED == -3020);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_CONFIG_TO_OSS_FAILED == -3030);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_PUT_NOTIFICATION_FAILED == -3040);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_TIMEOUT == -3050);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_FAILED == -3060);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_FILE_NOT_EXIST == -3070);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_GET_USER_UPLOAD_FAILED == -3080);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_FILE_OVER_SIZE == -3090);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_TO_OSS_FAILED == -3100);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_PATCH_PROJECT_FAILED == -3110);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_POST_TASK_FAILED == -3120);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SP_WAIT_PRINTER_FAILED == -3130);
    STATIC_CHECK(BAMBU_NETOWRK_ERR_PRINT_SP_ENC_FLAG_NOT_READY == -3140);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_LP_FILE_OVER_SIZE == -4010);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED == -4020);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED == -4030);
    STATIC_CHECK(BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED == -5010);
    STATIC_CHECK(BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED == -6010);
    STATIC_CHECK(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED == -6020);
}
