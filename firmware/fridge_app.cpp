#include "fridge_app.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <memory>
#include <mutex>
#include <string>

#include "application.h"
#include "board.h"
#include "cJSON.h"
#include "display/display.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fridge_core.h"
#include "mcp_server.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "web_embed.h"
#if CONFIG_FRIDGE_BATTERY_ADC_ENABLED
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#endif

namespace {
constexpr const char* kTag = "Fridge";
constexpr const char* kVersion = "fridge-0.1.0";
constexpr size_t kMaxBlob = 65536;
constexpr int64_t kConfirmationUs = 300LL * 1000000;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
Json Own(cJSON* value) { return Json(value, &cJSON_Delete); }
std::mutex mutex;
fridge::Inventory inventory;
nvs_handle_t storage = 0;
bool storage_ready = false;
std::string storage_error;
std::string last_commit_token;
std::atomic<bool> clock_synced{false};
std::string ip_address;
bool battery_available = false;
double battery_voltage = 0;
std::string battery_level = "unknown";
httpd_handle_t server = nullptr;

struct Pending {
    bool active = false;
    fridge::Inventory candidate;
    uint64_t base_revision = 0;
    uint32_t affected_id = 0;
    int64_t expires_us = 0;
    std::string token;
    std::string action;
};
Pending pending;

void String(cJSON* object, const char* key, const std::string& value) {
    cJSON_AddStringToObject(object, key, value.c_str());
}
std::string Print(cJSON* json) {
    char* raw = cJSON_PrintUnformatted(json);
    if (!raw)
        return {};
    std::string text(raw);
    cJSON_free(raw);
    return text;
}
Json Error(const std::string& error) {
    auto json = Own(cJSON_CreateObject());
    cJSON_AddBoolToObject(json.get(), "ok", false);
    String(json.get(), "error", error);
    return json;
}
std::string Today() {
    if (!clock_synced.load())
        return {};
    time_t now = time(nullptr);
    tm local{};
    localtime_r(&now, &local);
    if (local.tm_year < 125 || local.tm_year > 300)
        return {};
    char date[16];
    strftime(date, sizeof(date), "%Y-%m-%d", &local);
    return date;
}
Json ItemJson(const fridge::FoodItem& item, const std::string& today, bool evaluated) {
    auto json = Own(cJSON_CreateObject());
    cJSON_AddNumberToObject(json.get(), "id", item.id);
    String(json.get(), "name", item.name);
    cJSON_AddNumberToObject(json.get(), "quantity", item.quantity);
    String(json.get(), "produced_on", item.produced_on);
    String(json.get(), "expires_on", item.expires_on);
    String(json.get(), "stored_on", item.stored_on);
    String(json.get(), "opened_on", item.opened_on);
    String(json.get(), "opened_expires_on", item.opened_expires_on);
    if (evaluated) {
        const auto status = fridge::Evaluate(item, today);
        String(json.get(), "effective_expires_on", status.effective_expires_on);
        String(json.get(), "status", fridge::StockStatusName(status.status));
        if (status.days_remaining) {
            cJSON_AddNumberToObject(json.get(), "days_remaining", *status.days_remaining);
        } else {
            cJSON_AddNullToObject(json.get(), "days_remaining");
        }
        cJSON_AddBoolToObject(json.get(), "opened_deadline_unknown",
                              status.opened_deadline_unknown);
    }
    return json;
}
std::string Encode(const fridge::Inventory& candidate, const std::string& token) {
    auto root = Own(cJSON_CreateObject());
    cJSON_AddNumberToObject(root.get(), "schema_version", fridge::kSnapshotSchemaVersion);
    cJSON_AddNumberToObject(root.get(), "next_id", candidate.NextId());
    // Persist 64-bit revisions as decimal strings, without floating-point loss.
    String(root.get(), "revision", std::to_string(candidate.Revision()));
    String(root.get(), "last_commit_token", token);
    auto array = cJSON_AddArrayToObject(root.get(), "items");
    for (const auto& item : candidate.Items()) {
        cJSON_AddItemToArray(array, ItemJson(item, "", false).release());
    }
    return Print(root.get());
}
bool ReadString(cJSON* object, const char* key, std::string& out, size_t max) {
    auto value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(value) || !value->valuestring)
        return false;
    out = value->valuestring;
    return out.size() <= max;
}
bool ReadInt(cJSON* object, const char* key, uint32_t& out) {
    auto value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) || value->valuedouble < 0 ||
        value->valuedouble > UINT32_MAX || std::floor(value->valuedouble) != value->valuedouble)
        return false;
    out = static_cast<uint32_t>(value->valuedouble);
    return true;
}
bool Decode(const std::string& blob, fridge::Inventory& out, std::string& token) {
    auto root = Own(cJSON_ParseWithLengthOpts(blob.c_str(), blob.size() + 1, nullptr, true));
    if (!cJSON_IsObject(root.get()))
        return false;
    fridge::Snapshot snapshot;
    std::string revision;
    if (!ReadInt(root.get(), "schema_version", snapshot.schema_version) ||
        !ReadInt(root.get(), "next_id", snapshot.next_id) ||
        !ReadString(root.get(), "revision", revision, 20) || revision.empty() ||
        !ReadString(root.get(), "last_commit_token", token, 32))
        return false;
    snapshot.revision = 0;
    for (char digit : revision) {
        if (digit < '0' || digit > '9' || snapshot.revision > (UINT64_MAX - (digit - '0')) / 10)
            return false;
        snapshot.revision = snapshot.revision * 10 + (digit - '0');
    }
    auto array = cJSON_GetObjectItemCaseSensitive(root.get(), "items");
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) > static_cast<int>(fridge::kMaxBatches))
        return false;
    cJSON* row;
    cJSON_ArrayForEach (row, array) {
        fridge::FoodItem item;
        uint32_t quantity;
        if (!cJSON_IsObject(row) || !ReadInt(row, "id", item.id) ||
            !ReadInt(row, "quantity", quantity) || quantity > fridge::kMaxQuantity ||
            !ReadString(row, "name", item.name, fridge::kMaxNameBytes) ||
            !ReadString(row, "produced_on", item.produced_on, 10) ||
            !ReadString(row, "expires_on", item.expires_on, 10) ||
            !ReadString(row, "stored_on", item.stored_on, 10) ||
            !ReadString(row, "opened_on", item.opened_on, 10) ||
            !ReadString(row, "opened_expires_on", item.opened_expires_on, 10))
            return false;
        item.quantity = static_cast<int>(quantity);
        snapshot.items.push_back(std::move(item));
    }
    auto restored = fridge::Inventory::Restore(snapshot);
    if (!restored.ok())
        return false;
    out = std::move(restored.candidate);
    return true;
}
void Load() {
    esp_err_t err = nvs_flash_init_partition("fridge");
    if (err == ESP_OK)
        err = nvs_open_from_partition("fridge", "ledger", NVS_READWRITE, &storage);
    if (err != ESP_OK) {
        storage_error = std::string("账本分区无法打开，未自动擦除：") + esp_err_to_name(err);
        return;
    }
    size_t size = 0;
    err = nvs_get_blob(storage, "snapshot", nullptr, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        storage_ready = true;
        return;
    }
    if (err != ESP_OK || size == 0 || size > kMaxBlob) {
        storage_error = "账本读取失败或大小异常，原始数据已保留。";
        return;
    }
    std::string blob(size, '\0');
    err = nvs_get_blob(storage, "snapshot", blob.data(), &size);
    if (err != ESP_OK || !Decode(blob, inventory, last_commit_token)) {
        storage_error = "账本格式损坏或版本不兼容，禁止覆盖，请先备份分区。";
        return;
    }
    storage_ready = true;
}
bool Save(const fridge::Inventory& candidate, const std::string& token) {
    const auto blob = Encode(candidate, token);
    if (blob.empty() || blob.size() > kMaxBlob)
        return false;
    fridge::Inventory verified;
    std::string verified_token;
    if (!Decode(blob, verified, verified_token) || verified_token != token ||
        verified.Items().size() != candidate.Items().size() ||
        verified.Revision() != candidate.Revision() || verified.NextId() != candidate.NextId())
        return false;
    for (size_t i = 0; i < candidate.Items().size(); ++i) {
        const auto& a = candidate.Items()[i];
        const auto& b = verified.Items()[i];
        if (a.id != b.id || a.name != b.name || a.quantity != b.quantity ||
            a.expires_on != b.expires_on || a.produced_on != b.produced_on ||
            a.stored_on != b.stored_on || a.opened_on != b.opened_on ||
            a.opened_expires_on != b.opened_expires_on)
            return false;
    }
    auto err = nvs_set_blob(storage, "snapshot", blob.data(), blob.size());
    if (err == ESP_OK)
        err = nvs_commit(storage);
    if (err == ESP_OK)
        return true;
    // A failed flash write is uncertain. Stop all further writes until reboot
    // and reload; never let RAM and a possibly committed blob diverge silently.
    storage_ready = false;
    storage_error = std::string("闪存保存失败，请重启后核对账本：") + esp_err_to_name(err);
    return false;
}
Json State() {
    const auto today = Today();
    auto root = Own(cJSON_CreateObject());
    auto device = cJSON_AddObjectToObject(root.get(), "device");
    String(device, "name", "冰箱食物助手");
    String(device, "firmware", kVersion);
    String(device, "ip", ip_address);
    String(device, "web_url", ip_address.empty() ? "" : "http://" + ip_address + ":8080/");
    cJSON_AddNumberToObject(device, "uptime_s", esp_timer_get_time() / 1000000);
    cJSON_AddBoolToObject(device, "clock_valid", !today.empty());
    String(device, "local_date", today);
    String(device, "timezone", "Asia/Shanghai");
    auto battery = cJSON_AddObjectToObject(device, "battery");
    cJSON_AddBoolToObject(battery, "available", battery_available);
    if (battery_available)
        cJSON_AddNumberToObject(battery, "voltage_v", battery_voltage);
    else
        cJSON_AddNullToObject(battery, "voltage_v");
    String(battery, "level", battery_level);
    String(battery, "method", "voltage_estimate");
    auto ledger = cJSON_AddObjectToObject(root.get(), "inventory");
    cJSON_AddBoolToObject(ledger, "storage_ready", storage_ready);
    String(ledger, "storage_error", storage_error);
    cJSON_AddNumberToObject(ledger, "revision", static_cast<double>(inventory.Revision()));
    auto items = cJSON_AddArrayToObject(ledger, "items");
    for (const auto& item : inventory.Items()) {
        cJSON_AddItemToArray(items, ItemJson(item, today, true).release());
    }
    return root;
}
std::string Text(const PropertyList& p, const char* key) { return p[key].value<std::string>(); }
int Int(const PropertyList& p, const char* key) { return p[key].value<int>(); }
Property OptionalText(const char* key, size_t max) {
    return Property(key, kPropertyTypeString, std::string()).SetMaxLength(max);
}
ToolResult Prepare(const PropertyList& p) {
    std::lock_guard<std::mutex> lock(mutex);
    pending.active = false;
    if (!storage_ready)
        return ReturnValue(Print(Error(storage_error).get()));
    auto action = Text(p, "action");
    auto id = static_cast<uint32_t>(Int(p, "id"));
    int quantity = Int(p, "quantity");
    const auto name = Text(p, "name");
    const auto expires = Text(p, "expires_on");
    const auto produced = Text(p, "produced_on");
    const auto opened = Text(p, "opened_on");
    const auto opened_expires = Text(p, "opened_expires_on");
    fridge::MutationResult result;
    if (action == "add") {
        fridge::FoodItem item;
        item.name = name;
        item.quantity = quantity == 0 ? 1 : quantity;
        item.expires_on = expires;
        item.produced_on = produced;
        item.stored_on = Today();
        result = inventory.PrepareAdd(item);
    } else if (action == "consume") {
        result = inventory.PrepareConsume(id, quantity == 0 ? 1 : quantity);
    } else if (action == "remove") {
        result = inventory.PrepareRemove(id);
    } else if (action == "open") {
        result = inventory.PrepareOpen(id, opened.empty() ? Today() : opened, opened_expires,
                                       quantity == 0 ? 1 : quantity);
    } else if (action == "update") {
        const auto old = inventory.FindById(id);
        if (!old)
            return ReturnValue(Print(Error("未找到此批次，请先查询批次编号。").get()));
        auto item = *old;
        if (!name.empty())
            item.name = name;
        if (!expires.empty())
            item.expires_on = expires;
        if (!produced.empty())
            item.produced_on = produced;
        if (!opened.empty())
            item.opened_on = opened;
        if (!opened_expires.empty())
            item.opened_expires_on = opened_expires;
        if (quantity != 0)
            item.quantity = quantity;
        result = inventory.PrepareUpdate(id, item);
    } else {
        return ReturnValue(
            Print(Error("action 必须是 add / consume / remove / open / update。").get()));
    }
    if (!result.ok())
        return ReturnValue(Print(Error(result.error).get()));
    char token[33];
    uint32_t random[4];
    esp_fill_random(random, sizeof(random));
    snprintf(token, sizeof(token), "%08lx%08lx%08lx%08lx", (unsigned long)random[0],
             (unsigned long)random[1], (unsigned long)random[2], (unsigned long)random[3]);
    pending = {true,
               std::move(result.candidate),
               inventory.Revision(),
               result.affected_id,
               esp_timer_get_time() + kConfirmationUs,
               token,
               action};
    auto response = Own(cJSON_CreateObject());
    cJSON_AddBoolToObject(response.get(), "ok", true);
    cJSON_AddBoolToObject(response.get(), "needs_confirmation", true);
    String(response.get(), "confirmation_token", pending.token);
    String(response.get(), "action", action);
    cJSON_AddNumberToObject(response.get(), "batch_id", pending.affected_id);
    cJSON_AddNumberToObject(response.get(), "expires_in_seconds", 300);
    String(response.get(), "instruction",
           "尚未写入。向用户复述操作、食物、数量、生产日期（若有）、到期日及开封日期；用户明确确认"
           "后才调用 commit。查询或说拿一下不能当作扣减确认。删除整批须说明原数量。");
    if (const auto before = inventory.FindById(id)) {
        cJSON_AddItemToObject(response.get(), "before", ItemJson(*before, Today(), true).release());
    }
    if (const auto after = pending.candidate.FindById(pending.affected_id)) {
        cJSON_AddItemToObject(response.get(), "after", ItemJson(*after, Today(), true).release());
    } else {
        cJSON_AddNullToObject(response.get(), "after");
    }
    return ReturnValue(Print(response.get()));
}
ToolResult Commit(const PropertyList& p) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!p["confirmed"].value<bool>())
        return ReturnValue(Print(Error("未获得用户确认，未修改。").get()));
    const auto token = Text(p, "confirmation_token");
    if (!storage_ready)
        return ReturnValue(Print(Error(storage_error).get()));
    if (!token.empty() && token == last_commit_token)
        return ReturnValue(std::string("已保存；这是相同确认的重试，未重复操作。"));
    if (!pending.active || token != pending.token || esp_timer_get_time() > pending.expires_us ||
        pending.base_revision != inventory.Revision()) {
        return ReturnValue(Print(Error("确认已失效或账本已变化，请重新准备并请用户确认。").get()));
    }
    if (!Save(pending.candidate, token))
        return ReturnValue(
            Print(Error(storage_error.empty() ? "保存失败，未报告成功。" : storage_error).get()));
    inventory = std::move(pending.candidate);
    last_commit_token = token;
    pending.active = false;
    return ReturnValue(std::string("已确认并保存到设备闪存，网页会自动更新。"));
}
void RegisterTools() {
    auto& mcp = McpServer::GetInstance();
    mcp.AddTool(
        "self.fridge.list",
        "查询冰箱本地账本；每次问食物状态或拿一下都先用它，绝不自动扣数量。name留空列全部，否则精确"
        "匹配名称，按offset翻页。不同批次必须分别告知并让用户选择。status只比较日期，不代表食品安全"
        "；clock_valid=false不能判断过期。opened_deadline_unknown=true须提示开封后期限未知。",
        PropertyList({OptionalText("name", 96), Property("offset", kPropertyTypeInteger, 0, 0, 100),
                      Property("limit", kPropertyTypeInteger, 20, 1, 20)}),
        [](const PropertyList& p) -> ToolResult {
            std::lock_guard<std::mutex> lock(mutex);
            if (!storage_ready)
                return ReturnValue(Print(Error(storage_error).get()));
            const auto name = Text(p, "name");
            const auto today = Today();
            const auto items = name.empty() ? inventory.Items() : inventory.FindByName(name);
            auto root = Own(cJSON_CreateObject());
            String(root.get(), "local_date", today);
            cJSON_AddBoolToObject(root.get(), "clock_valid", !today.empty());
            cJSON_AddNumberToObject(root.get(), "total", items.size());
            const auto offset = static_cast<size_t>(Int(p, "offset"));
            const auto end = std::min(items.size(), offset + Int(p, "limit"));
            cJSON_AddNumberToObject(root.get(), "next_offset",
                                    end < items.size() ? static_cast<int>(end) : -1);
            auto array = cJSON_AddArrayToObject(root.get(), "items");
            for (size_t i = offset; i < end; ++i)
                cJSON_AddItemToArray(array, ItemJson(items[i], today, true).release());
            return ReturnValue(Print(root.get()));
        });
    mcp.AddTool("self.fridge.prepare",
                "准备修改本地账本，不立即保存。action:add登记,consume明确用掉/"
                "拿走若干份,remove删除整批,open开封指定份数（默认1，部分开封拆批）,"
                "update更正字段。add必须name及包装上明确expires_on；所有日期YYYY-MM-"
                "DD，缺失日期必须询问，不猜保质期。produced_on可空；quantity默认add/consume/"
                "open为1。update空字段保留原值。id由list取得，不能猜。仅‘拿一下/"
                "看看’应查询，不能consume。返回后向用户复述并等待明确确认。",
                PropertyList({Property("action", kPropertyTypeString).SetMaxLength(16),
                              Property("id", kPropertyTypeInteger, 0, 0, INT32_MAX),
                              Property("quantity", kPropertyTypeInteger, 0, 0, 999),
                              OptionalText("name", 96), OptionalText("expires_on", 10),
                              OptionalText("produced_on", 10), OptionalText("opened_on", 10),
                              OptionalText("opened_expires_on", 10)}),
                Prepare);
    mcp.AddTool("self.fridge.commit",
                "仅在已经复述prepare结果且用户明确确认后保存。confirmation_"
                "token必须原样用prepare返回值；confirmed仅在用户确认时为true。用户只查询、说拿一下"
                "、或尚未回应时禁止调用。",
                PropertyList({Property("confirmation_token", kPropertyTypeString).SetMaxLength(32),
                              Property("confirmed", kPropertyTypeBoolean)}),
                Commit);
    mcp.AddTool("self.fridge.cancel", "用户取消刚才的待确认操作；不会删除已保存账本。",
                PropertyList(), [](const PropertyList&) -> ToolResult {
                    std::lock_guard<std::mutex> lock(mutex);
                    pending.active = false;
                    return ReturnValue(std::string("已取消待确认操作。"));
                });
    mcp.AddTool("self.fridge.device",
                "查询本地网页访问地址、时间同步、电池电压和存储状态。电池只给粗略高/中/"
                "低，不给精确百分比、剩余mAh或续航承诺。手机须与设备同Wi-Fi，网页为只读。",
                PropertyList(), [](const PropertyList&) -> ToolResult {
                    std::lock_guard<std::mutex> lock(mutex);
                    auto root = State();
                    auto result =
                        Own(cJSON_Duplicate(cJSON_GetObjectItem(root.get(), "device"), true));
                    cJSON_AddBoolToObject(result.get(), "storage_ready", storage_ready);
                    String(result.get(), "storage_error", storage_error);
                    return ReturnValue(Print(result.get()));
                });
}
void Headers(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(
        req, "Content-Security-Policy",
        "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
        "img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'");
}
void StartHttp() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 8080;
    config.ctrl_port = 32769;
    config.stack_size = 8192;
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    if (httpd_start(&server, &config) != ESP_OK) {
        server = nullptr;
        return;
    }
    httpd_uri_t page{};
    page.uri = "/";
    page.method = HTTP_GET;
    page.handler = [](httpd_req_t* req) -> esp_err_t {
        Headers(req);
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        return httpd_resp_send(req, reinterpret_cast<const char*>(kFridgeWebGzip),
                               kFridgeWebGzipSize);
    };
    httpd_uri_t api{};
    api.uri = "/api/state";
    api.method = HTTP_GET;
    api.handler = [](httpd_req_t* req) -> esp_err_t {
        std::string body;
        {
            std::lock_guard<std::mutex> lock(mutex);
            body = Print(State().get());
        }
        Headers(req);
        httpd_resp_set_type(req, "application/json; charset=utf-8");
        if (body.empty())
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "allocation failed");
        return httpd_resp_send(req, body.data(), body.size());
    };
    if (httpd_register_uri_handler(server, &page) != ESP_OK ||
        httpd_register_uri_handler(server, &api) != ESP_OK) {
        httpd_stop(server);
        server = nullptr;
    }
}

#if CONFIG_FRIDGE_BATTERY_ADC_ENABLED
adc_oneshot_unit_handle_t adc_unit = nullptr;
adc_cali_handle_t adc_cal = nullptr;
bool InitBattery() {
    adc_oneshot_unit_init_cfg_t unit{};
    unit.unit_id = ADC_UNIT_1;
    if (adc_oneshot_new_unit(&unit, &adc_unit) != ESP_OK)
        return false;
    adc_oneshot_chan_cfg_t channel{};
    channel.atten = ADC_ATTEN_DB_12;
    channel.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_oneshot_config_channel(adc_unit, ADC_CHANNEL_0, &channel) != ESP_OK)
        return false;
    adc_cali_curve_fitting_config_t cal{};
    cal.unit_id = ADC_UNIT_1;
    cal.chan = ADC_CHANNEL_0;
    cal.atten = ADC_ATTEN_DB_12;
    cal.bitwidth = ADC_BITWIDTH_DEFAULT;
    return adc_cali_create_scheme_curve_fitting(&cal, &adc_cal) == ESP_OK;
}
void SampleBattery() {
    int sum = 0;
    bool ok = adc_cal != nullptr;
    for (int i = 0; i < 32 && ok; ++i) {
        int raw = 0, mv = 0;
        ok = adc_oneshot_read(adc_unit, ADC_CHANNEL_0, &raw) == ESP_OK &&
             adc_cali_raw_to_voltage(adc_cal, raw, &mv) == ESP_OK;
        sum += mv;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    // GPIO1: battery+ -> 100k -> ADC -> 100k -> GND, 100nF ADC to GND.
    const double volts = sum / 32.0 * 2.0 / 1000.0;
    std::lock_guard<std::mutex> lock(mutex);
    battery_available = ok && volts >= 2.5 && volts <= 4.35;
    battery_voltage = volts;
    battery_level = !battery_available ? "unknown"
                    : volts < 3.60     ? "low"
                    : volts < 3.90     ? "medium"
                                       : "high";
}
#endif

void ServiceTask(void*) {
    bool ntp_started = false;
    int ticks = 0;
    for (;;) {
        auto netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t info{};
        const bool connected = netif && esp_netif_is_netif_up(netif) &&
                               esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0;
        if (connected) {
            char ip[16];
            snprintf(ip, sizeof(ip), IPSTR, IP2STR(&info.ip));
            {
                std::lock_guard<std::mutex> lock(mutex);
                ip_address = ip;
            }
            if (!server)
                StartHttp();
            if (!ntp_started) {
                esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
                config.sync_cb = [](timeval*) { clock_synced.store(true); };
                ntp_started = esp_netif_sntp_init(&config) == ESP_OK;
            }
            // UI mutations run on the application thread; no audio shutdown.
            Application::GetInstance().Schedule([address = std::string(ip)]() {
                static int64_t idle_since = 0;
                static bool dimmed = false;
                static std::string announced;
                auto& app = Application::GetInstance();
                auto backlight = Board::GetInstance().GetBacklight();
                if (app.GetDeviceState() == kDeviceStateIdle) {
                    if (!idle_since)
                        idle_since = esp_timer_get_time();
                    if (announced != address) {
                        Board::GetInstance().GetDisplay()->ShowNotification(
                            "网页 " + address + ":8080", 10000);
                        announced = address;
                    }
                    if (!dimmed && backlight && esp_timer_get_time() - idle_since > 45000000) {
                        backlight->SetBrightness(0);
                        dimmed = true;
                    }
                } else {
                    idle_since = 0;
                    if (dimmed && backlight) {
                        backlight->RestoreBrightness();
                        dimmed = false;
                    }
                }
            });
        } else {
            std::lock_guard<std::mutex> lock(mutex);
            ip_address.clear();
        }
#if CONFIG_FRIDGE_BATTERY_ADC_ENABLED
        if (ticks % 30 == 0)
            SampleBattery();
#endif
        ++ticks;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
}  // namespace

FridgeApp& FridgeApp::GetInstance() {
    static FridgeApp app;
    return app;
}
void FridgeApp::Start() {
    static bool started = false;
    if (started)
        return;
    started = true;
    setenv("TZ", "CST-8", 1);
    tzset();
    Load();
    RegisterTools();
#if CONFIG_FRIDGE_BATTERY_ADC_ENABLED
    if (!InitBattery())
        ESP_LOGW(kTag, "Battery calibration unavailable; voltage will be unknown");
#endif
    if (xTaskCreate(ServiceTask, "fridge_service", 8192, nullptr, 2, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "Cannot start local web/battery service");
    }
    ESP_LOGI(kTag, "Local ledger ready=%d; batches=%u", storage_ready,
             (unsigned)inventory.Items().size());
}
