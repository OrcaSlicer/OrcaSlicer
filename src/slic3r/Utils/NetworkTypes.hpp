#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Slic3r {

// Types and result codes every network agent shares. The Bambu plug-in takes or returns the types too, so
// it fixes their layouts. The codes have the numbers of the plug-in's own (see bambu_networking.hpp), which
// users quote and Python agents return.

#define ORCA_NETWORK_SUCCESS                           0
#define ORCA_NETWORK_ERR_INVALID_HANDLE                -1
#define ORCA_NETWORK_ERR_CONNECT_FAILED                -2
#define ORCA_NETWORK_ERR_SEND_MSG_FAILED               -4
#define ORCA_NETWORK_ERR_BIND_FAILED                   -5
#define ORCA_NETWORK_ERR_PUT_SETTING_FAILED            -8
#define ORCA_NETWORK_ERR_GET_SETTING_LIST_FAILED       -9
#define ORCA_NETWORK_ERR_DEL_SETTING_FAILED            -10
#define ORCA_NETWORK_ERR_FILE_NOT_EXIST                -14
#define ORCA_NETWORK_ERR_FILE_OVER_SIZE                -15
#define ORCA_NETWORK_ERR_CHECK_MD5_FAILED              -16
#define ORCA_NETWORK_ERR_TIMEOUT                       -17
#define ORCA_NETWORK_ERR_CANCELED                      -18
#define ORCA_NETWORK_ERR_INVALID_RESULT                -19
#define ORCA_NETWORK_ERR_FTP_UPLOAD_FAILED             -20
#define ORCA_NETWORK_ERR_GET_RATING_ID_FAILED          -21
#define ORCA_NETWORK_ERR_OPEN_FILE_FAILED              -22
#define ORCA_NETWORK_ERR_PARSE_CONFIG_FAILED           -23
#define ORCA_NETWORK_ERR_NO_CORRESPONDING_BUCKET       -24

//bind error
#define ORCA_NETWORK_ERR_BIND_CREATE_SOCKET_FAILED          -1010 //failed to create socket
#define ORCA_NETWORK_ERR_BIND_SOCKET_CONNECT_FAILED         -1020 //failed to socket connect
#define ORCA_NETWORK_ERR_BIND_PUBLISH_LOGIN_REQUEST         -1030 //failed to publish login request
#define ORCA_NETWORK_ERR_BIND_GET_PRINTER_TICKET_TIMEOUT    -1040 //timeout to get ticket from printer
#define ORCA_NETWORK_ERR_BIND_GET_CLOUD_TICKET_TIMEOUT      -1050 //timeout to get ticket from cloud server
#define ORCA_NETWORK_ERR_BIND_POST_TICKET_TO_CLOUD_FAILED   -1060 //failed to post ticket to cloud server
#define ORCA_NETWORK_ERR_BIND_PARSE_LOGIN_REPORT_FAILED     -1070 //failed to parse login report reason no error code
#define ORCA_NETWORK_ERR_BIND_ECODE_LOGIN_REPORT_FAILED     -1080 //failed to parse login report reason has error code
#define ORCA_NETWORK_ERR_BIND_RECEIVE_LOGIN_REPORT_TIMEOUT  -1090 //timeout to receive login report

//connection to printer failed
#define ORCA_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED              -6010 //Connection to printer failed
#define ORCA_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED               -6020 //Connection to server failed

//a print job or an upload failed
#define ORCA_NETWORK_ERR_PRINT_UPLOAD_FAILED                        -4020 //the file of a print could not be uploaded
#define ORCA_NETWORK_ERR_PRINT_START_FAILED                         -4030 //the start command could not be sent
#define ORCA_NETWORK_ERR_SEND_UPLOAD_FAILED                         -5010 //a file sent without printing could not be uploaded

//iot preset type strings
#define IOT_PRINTER_TYPE_STRING     "printer"
#define IOT_FILAMENT_STRING         "filament"
#define IOT_PRINT_TYPE_STRING       "print"

#define IOT_JSON_KEY_VERSION            "version"
#define IOT_JSON_KEY_NAME               "name"
#define IOT_JSON_KEY_TYPE               "type"
#define IOT_JSON_KEY_UPDATE_TIME        "update_time"
#define IOT_JSON_KEY_UPDATED_TIME        "updated_time"
#define IOT_JSON_KEY_BASE_ID            "base_id"
#define IOT_JSON_KEY_SETTING_ID         "setting_id"
#define IOT_JSON_KEY_FILAMENT_ID        "filament_id"
#define IOT_JSON_KEY_USER_ID            "user_id"

// printer callbacks
typedef std::function<void(std::string topic_str)>  OnPrinterConnectedFn;
typedef std::function<void(int status, std::string dev_id, std::string msg)> OnLocalConnectedFn;
typedef std::function<void(int return_code, int reason_code)>                OnServerConnectedFn;
typedef std::function<void(std::string dev_id, std::string msg)> OnMessageFn;
// http callbacks
typedef std::function<void(unsigned http_code, std::string http_body)> OnHttpErrorFn;
typedef std::function<std::string()>                GetCountryCodeFn;
typedef std::function<void(std::string topic)>      GetSubscribeFailureFn;
// print callbacks
typedef std::function<void(int status, int code, std::string msg)> OnUpdateStatusFn;
typedef std::function<bool()>                       WasCancelledFn;
typedef std::function<bool(int status, std::string job_info)> OnWaitFn;
typedef std::function<void(int online_login, bool login)> OnUserLoginFn;
// local callbacks
typedef std::function<void(std::string dev_info_json_str)> OnMsgArrivedFn;
// queue call to main thread
typedef std::function<void(std::function<void()>)> QueueOnMainFn;

typedef std::function<void(int progress)> ProgressFn;
typedef std::function<void(int retcode, std::string info)> LoginFn;
typedef std::function<void(int result, std::string info)> ResultFn;
typedef std::function<bool()> CancelFn;
typedef std::function<bool(std::map<std::string, std::string> info)> CheckFn;

//err callbacks
typedef std::function<void(std::string url, int status)> OnServerErrFn;

enum SendingPrintJobStage {
    PrintingStageCreate = 0,
    PrintingStageUpload = 1,
    PrintingStageWaiting = 2,
    PrintingStageSending = 3,
    PrintingStageRecord  = 4,
    PrintingStageWaitPrinter = 5,
    PrintingStageFinished = 6,
    PrintingStageERROR = 7,
    PrintingStageLimit = 8,
};

enum PublishingStage {
    PublishingCreate    = 0,
    PublishingUpload    = 1,
    PublishingWaiting   = 2,
    PublishingJumpUrl   = 3,
};

enum BindJobStage {
    LoginStageConnect = 0,
    LoginStageLogin = 1,
    LoginStageWaitForLogin = 2,
    LoginStageGetIdentify = 3,
    LoginStageWaitAuth = 4,
    LoginStageFinished = 5,
};

enum ConnectStatus {
    ConnectStatusOk = 0,
    ConnectStatusFailed = 1,
    ConnectStatusLost = 2,
};

struct detectResult {
    std::string    result_msg;
    std::string    command;
    std::string    dev_id;
    std::string    model_id;
    std::string    dev_name;
    std::string    version;
    std::string    bind_state;
    std::string    connect_type;
};

struct TaskQueryParams
{
    std::string dev_id;
    int status = 0;
    int offset = 0;
    int limit = 20;
};

struct FilamentQueryParams
{
    std::string category;
    std::string status;
    std::string spool_id;
    std::string rfid;
    int offset = 0;
    int limit = 20;
};

struct FilamentDeleteParams
{
    std::vector<std::string> ids;
    std::vector<std::string> rfids;
};

struct AmsSyncItem {
    std::string RFID;
    std::string filamentVendor;
    std::string filamentType;
    std::string filamentName;
    std::string filamentId;
    bool        isSupport      = false;
    std::string color;
    int         colorType      = 0;
    std::vector<std::string> colors;
    int         netWeight      = 0;
    int         totalNetWeight = 0;
    std::string trayIdName;
    std::string note;
    std::string amsSn;
    std::string slotId;
    int         amsId          = 0;
    int         amsType        = 0;
    bool        createNew      = false;
};

struct AmsSyncParams {
    std::string              devId;
    std::vector<AmsSyncItem> items;
};

struct PublishParams {
    std::string     project_name;
    std::string     project_3mf_file;
    std::string     preset_name;
    std::string     project_model_id;
    std::string     design_id;
    std::string     config_filename;
};

struct NetworkLibraryLoadError {
    bool has_error = false;
    std::string message;
    std::string technical_details;
    std::string attempted_path;
};

} // namespace Slic3r
