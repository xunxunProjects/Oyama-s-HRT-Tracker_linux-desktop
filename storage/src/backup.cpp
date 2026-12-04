#include <oyama/storage/backup.h>
#include <oyama/storage/backup_crypto.h>
#include <oyama/storage/json_limits.h>
#include <oyama/storage/secret.h>

#include <oyama/storage/storage.h>
#include <oyama/storage/vault_dose_event_repository.h>
#include <oyama/storage/vault_json_record_repository.h>
#include <oyama/storage/vault_lab_result_repository.h>
#include <oyama/storage/vault_preferences_repository.h>
#include <oyama/storage/vault_settings_repository.h>
#include <oyama/storage/vault_store.h>
#include <oyama/storage/vault_tombstone_repository.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace oyama { namespace storage {
namespace {

using json = nlohmann::json;

constexpr const char* kFormat = "oyama-hrt-complete-backup";
constexpr int kFormatVersion = 1;
constexpr std::int64_t kClockSkewMs = std::int64_t{5} * 60 * 1000;
constexpr std::int64_t kTombstoneTtlMs = 180LL * 24 * 60 * 60 * 1000;
constexpr std::size_t kTombstoneMaxPerKind = 5000;
constexpr std::size_t kMaxEntries = 20000;
constexpr std::size_t kMaxRecordJsonDepth = 16;
constexpr std::size_t kMaxExtrasBytes = 16U * 1024U;
constexpr std::size_t kMaxPkParamsBytes = 16U * 1024U;
constexpr std::size_t kMaxPreferenceBytes = 4U * 1024U;
constexpr double kDoseMax = 10000.0;
constexpr double kTimeMax = 1500000.0;
constexpr double kWeightMin = 20.0;
constexpr double kWeightMax = 400.0;

template <std::size_t N>
bool contains(const std::array<oyama::string_view, N>& values,
              const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

const std::array<oyama::string_view, 6> kRoutes = {
    "oral", "sublingual", "injection", "patchApply", "patchRemove", "gel"};
const std::array<oyama::string_view, 17> kEsters = {
    "E2",  "EB",   "EV",  "EC",   "EN",   "EU",  "CPA", "T",   "TC",
    "TE",  "TU",   "SPIRO", "BICA", "MPA", "LEUP", "TRIP", "RLX"};
const std::array<oyama::string_view, 4> kUnits = {"pg/ml", "pmol/l", "ng/dl",
                                                    "nmol/l"};
const std::array<oyama::string_view, 2> kAssays = {"immuno", "lcms"};
const std::array<oyama::string_view, 4> kCalibrationMethods = {
    "off", "ekf", "ou_kalman", "mipd"};
const std::array<oyama::string_view, 2> kHistoryModes = {"forward",
                                                           "retrospective"};
const std::array<oyama::string_view, 6> kPreferences = {
    "app-theme", "hrt-lang", "app-show-prediction", "app-hide-site-label",
    "hrt-supply-lead-days", "ui-mode"};
const std::array<oyama::string_view, 3> kForbiddenIds = {
    "__proto__", "prototype", "constructor"};

std::string mode_key(Mode mode) {
    return to_string(mode);
}

bool finite(double value) {
    return std::isfinite(value);
}

bool known_route(const std::string& value) {
    return contains(kRoutes, value);
}

bool known_ester(const std::string& value) {
    return contains(kEsters, value);
}

std::string iso_utc(std::int64_t now_ms) {
    const std::time_t seconds = static_cast<std::time_t>(now_ms / 1000);
    std::tm tm{};
    gmtime_r(&seconds, &tm);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buffer;
}

std::string canonical(const json& value) {
    // nlohmann::json stores objects in sorted key order, so dump() is stable.
    return value.dump();
}

// Iterative, string/escape-aware scan lives in json_limits.h so the vault
// codec enforces the same depth bound as the backup parser.

bool json_depth_exceeds(const json& value, std::size_t max_depth) {
    std::vector<std::pair<const json*, std::size_t>> stack;
    stack.emplace_back(&value, 1);
    while (!stack.empty()) {
        const std::pair<const json*, std::size_t>& _entry = stack.back();
        const json* node = _entry.first;
        std::size_t depth = _entry.second;
        stack.pop_back();
        if (depth > max_depth) {
            return true;
        }
        if (node->is_object()) {
            for (auto it = node->begin(); it != node->end(); ++it) {
                stack.emplace_back(&it.value(), depth + 1);
            }
        } else if (node->is_array()) {
            for (const auto& child : *node) {
                stack.emplace_back(&child, depth + 1);
            }
        }
    }
    return false;
}

// Caps a single record value before it is copied or dumped recursively.
bool checked_dump(const json& value, std::size_t max_bytes,
                  const char* label, std::string* text, std::string& error,
                  const std::string& where) {
    if (json_depth_exceeds(value, kMaxRecordJsonDepth)) {
        error = where + ": " + label + " is nested too deeply";
        return false;
    }
    auto dumped = value.dump();
    if (dumped.size() > max_bytes) {
        error = where + ": " + label + " is too large";
        return false;
    }
    if (text != nullptr) {
        *text = std::move(dumped);
    }
    return true;
}

json parse_stored_json(oyama::string_view text) {
    if (text.size() > kMaxBackupFileBytes) {
        throw Error("stored JSON is too large");
    }
    if (!depth_within(text, kMaxBackupJsonDepth)) {
        throw Error("stored JSON is nested too deeply");
    }
    try {
        return json::parse(text.begin(), text.end());
    } catch (const std::exception& error) {
        throw Error("could not parse stored JSON: " +
                    std::string(error.what()));
    }
}

bool id_ok(const json& value, std::string& id) {
    if (!value.is_string()) {
        return false;
    }
    const std::string raw = value.get<std::string>();
    if (raw.empty() || contains(kForbiddenIds, raw)) {
        return false;
    }
    id = canonical_uuid(raw);
    return !id.empty();
}

bool read_stamp(const json& object, const char* key, std::int64_t now_ms,
                oyama::optional<std::int64_t>& out, std::string& error,
                bool allow_missing = true) {
    if (!object.contains(key)) {
        if (allow_missing) {
            return true;
        }
        error = std::string("missing ") + key;
        return false;
    }
    const auto& value = object.at(key);
    if (value.is_null()) {
        return true;
    }
    if (!value.is_number() || !finite(value.get<double>())) {
        error = std::string(key) + " must be a finite number";
        return false;
    }
    const double number = value.get<double>();
    if (number <= 0 || number > static_cast<double>(now_ms + kClockSkewMs)) {
        error = std::string(key) + " is out of range";
        return false;
    }
    out = static_cast<std::int64_t>(number);
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool required_string(const json& object, const char* key, std::string& out,
                     std::string& error) {
    if (!object.contains(key) || !object.at(key).is_string()) {
        error = std::string("missing or invalid ") + key;
        return false;
    }
    out = object.at(key).get<std::string>();
    if (out.empty()) {
        error = std::string(key) + " must not be empty";
        return false;
    }
    return true;
}

bool required_number(const json& object, const char* key, double& out,
                     std::string& error) {
    if (!object.contains(key) || !object.at(key).is_number()) {
        error = std::string("missing or invalid ") + key;
        return false;
    }
    out = object.at(key).get<double>();
    if (!finite(out)) {
        error = std::string(key) + " must be finite";
        return false;
    }
    return true;
}

bool required_integer(const json& object, const char* key,
                      std::int64_t& out, std::string& error) {
    if (!object.contains(key) || !object.at(key).is_number_integer()) {
        error = std::string("missing or invalid ") + key;
        return false;
    }
    out = object.at(key).get<std::int64_t>();
    return true;
}

const json& extras_object(const json& object, std::vector<std::string>& issues,
                          const std::string& where) {
    static const json empty = json::object();
    if (!object.contains("extras")) {
        return empty;
    }
    if (!object.at("extras").is_object()) {
        issues.push_back(where + ": extras must be an object; using {}");
        return empty;
    }
    return object.at("extras");
}

struct ParsedMode {
    std::string key;
    std::vector<DoseEvent> events;
    std::vector<LabResult> labs;
    std::vector<JsonRecord> templates;
    std::vector<JsonRecord> quick;
    std::vector<JsonRecord> supplies;
    std::vector<JsonRecord> plan;
    std::map<std::string, std::int64_t> deletion_events;
    std::map<std::string, std::int64_t> deletion_labs;
    std::map<std::string, std::int64_t> deletion_templates;
    std::set<std::string> blocked;
    bool events_present{false};
    bool labs_present{false};
    bool templates_present{false};
    bool quick_present{false};
    bool supplies_present{false};
    bool plan_present{false};
    bool deletions_present{false};
};

struct ParsedBundle {
    bool valid{false};
    std::vector<std::string> errors;
    std::vector<std::string> issues;
    std::vector<std::string> missing;
    std::map<std::string, ParsedMode> modes;
    bool weight_present{false};
    double weight{0};
    oyama::optional<std::int64_t> weight_stamp;
    bool birth_present{false};
    int birth_year{0};
    oyama::optional<std::int64_t> birth_stamp;
    bool pk_present{false};
    bool pk_null{false};
    std::string pk_json{"{}"};
    oyama::optional<std::int64_t> pk_stamp;
    bool calibration_present{false};
    std::string calibration_method;
    std::string calibration_history;
    std::map<std::string, std::string> preferences;
};

struct ParseArrayFn {
    const json& block;
    const Mode mode;
    const std::int64_t now_ms;
    ParsedBundle& parsed;
    const std::string& key;
    template <typename ParseOne, typename Target>
    void operator()(const char* name, ParseOne parse_one, Target& target,
                    bool& present, std::set<std::string>& blocked) const {
        present = block.contains(name);
        if (!present) {
            parsed.missing.push_back(key + "." + name);
            return;
        }
        if (!block.at(name).is_array()) {
            blocked.insert(key + "." + name);
            parsed.issues.push_back(key + "." + name +
                                    ": category must be an array");
            return;
        }
        if (block.at(name).size() > kMaxEntries) {
            blocked.insert(key + "." + name);
            parsed.issues.push_back(key + "." + name +
                                    ": more than 20000 entries");
            return;
        }
        std::set<std::string> ids;
        for (std::size_t i = 0; i < block.at(name).size(); ++i) {
            typename std::remove_reference<decltype(target)>::type::value_type
                record;
            std::string error;
            if (!parse_one(block.at(name).at(i), mode, now_ms, record,
                           parsed.issues, error,
                           key + "." + name + "[" +
                               std::to_string(i) + "]") ||
                !ids.insert(record.id).second) {
                blocked.insert(key + "." + name);
                if (!error.empty()) {
                    parsed.issues.push_back(error);
                } else {
                    parsed.issues.push_back(
                        key + "." + name + ": duplicate id");
                }
                return;
            }
            target.push_back(std::move(record));
        }
    }
};

struct LocalState {
    Settings settings;
    std::vector<Preference> preferences;
    std::vector<Tombstone> tombstones;
    std::map<std::string, std::vector<DoseEvent>> events;
    std::map<std::string, std::vector<LabResult>> labs;
    std::map<std::string, std::vector<JsonRecord>> templates;
    std::map<std::string, std::vector<JsonRecord>> quick;
    std::map<std::string, std::vector<JsonRecord>> supplies;
    std::map<std::string, std::vector<JsonRecord>> plan;
};

struct MergedState {
    Settings settings;
    std::map<std::string, std::vector<DoseEvent>> events;
    std::map<std::string, std::vector<LabResult>> labs;
    std::map<std::string, std::vector<JsonRecord>> templates;
    std::map<std::string, std::vector<JsonRecord>> quick;
    std::map<std::string, std::vector<JsonRecord>> supplies;
    std::map<std::string, std::vector<JsonRecord>> plan;
    std::map<std::string, std::map<std::string, std::int64_t>> tombstones;
    std::map<std::string, Preference> preferences;
    BackupPreview preview;
};

bool parse_event(const json& value, Mode mode, std::int64_t now_ms,
                 DoseEvent& event, std::vector<std::string>& issues,
                 std::string& error, const std::string& where) {
    if (!value.is_object()) {
        error = where + ": event must be an object";
        return false;
    }
    std::string route;
    std::string ester;
    if (!id_ok(value.value("id", json()), event.id)) {
        error = where + ": event id must be a UUID";
        return false;
    }
    if (!required_string(value, "route", route, error) || !known_route(route)) {
        error = where + ": invalid route";
        return false;
    }
    if (!required_string(value, "ester", ester, error) || !known_ester(ester)) {
        error = where + ": invalid ester";
        return false;
    }
    if (!required_number(value, "timeH", event.time_h, error) ||
        event.time_h < 0 || event.time_h > kTimeMax) {
        error = where + ": timeH is out of range";
        return false;
    }
    if (!required_number(value, "doseMG", event.dose_mg, error) ||
        event.dose_mg < 0 || event.dose_mg > kDoseMax) {
        error = where + ": doseMG is out of range";
        return false;
    }
    if (!read_stamp(value, "updatedAt", now_ms, event.updated_at, error)) {
        error = where + ": " + error;
        return false;
    }
    if (value.contains("createdAt") && !value.at("createdAt").is_null()) {
        std::int64_t created = 0;
        if (!required_integer(value, "createdAt", created, error)) {
            error = where + ": " + error;
            return false;
        }
        if (created < 0) {
            error = where + ": createdAt must not be negative";
            return false;
        }
        event.created_at = created;
    }
    event.mode = mode;
    event.route = route;
    event.ester = ester;
    const auto& extras = extras_object(value, issues, where);
    if (!checked_dump(extras, kMaxExtrasBytes, "extras",
                      &event.extras_json, error, where)) {
        return false;
    }
    return true;
}

bool parse_lab(const json& value, Mode mode, std::int64_t now_ms,
               LabResult& lab, std::vector<std::string>& issues,
               std::string& error, const std::string& where) {
    if (!value.is_object()) {
        error = where + ": lab result must be an object";
        return false;
    }
    if (!id_ok(value.value("id", json()), lab.id)) {
        error = where + ": lab id must be a UUID";
        return false;
    }
    if (!required_number(value, "timeH", lab.time_h, error) || lab.time_h < 0 ||
        lab.time_h > kTimeMax) {
        error = where + ": lab timeH is out of range";
        return false;
    }
    if (!required_number(value, "concValue", lab.value, error) ||
        !finite(lab.value)) {
        error = where + ": lab concValue is invalid";
        return false;
    }
    if (!required_string(value, "unit", lab.unit, error) ||
        !contains(kUnits, lab.unit)) {
        error = where + ": invalid lab unit";
        return false;
    }
    if (value.contains("assay") && !value.at("assay").is_null()) {
        if (!value.at("assay").is_string() ||
            !contains(kAssays, value.at("assay").get<std::string>())) {
            error = where + ": invalid lab assay";
            return false;
        }
        lab.assay = value.at("assay").get<std::string>();
    } else {
        lab.assay = "immuno";
        issues.push_back(where + ": missing lab assay; defaulted to immuno");
    }
    if (!read_stamp(value, "updatedAt", now_ms, lab.updated_at, error)) {
        error = where + ": " + error;
        return false;
    }
    if (value.contains("createdAt") && !value.at("createdAt").is_null()) {
        std::int64_t created = 0;
        if (!required_integer(value, "createdAt", created, error)) {
            error = where + ": " + error;
            return false;
        }
        if (created < 0) {
            error = where + ": createdAt must not be negative";
            return false;
        }
        lab.created_at = created;
    }
    lab.mode = mode;
    return true;
}

bool parse_template(const json& value, Mode mode, std::int64_t now_ms,
                    JsonRecord& record, std::vector<std::string>& issues,
                    std::string& error, const std::string& where) {
    if (!value.is_object()) {
        error = where + ": template must be an object";
        return false;
    }
    if (!id_ok(value.value("id", json()), record.id)) {
        error = where + ": template id must be a UUID";
        return false;
    }
    std::string name;
    std::string route;
    std::string ester;
    double dose = 0;
    std::int64_t created = 0;
    if (!required_string(value, "name", name, error) ||
        !required_string(value, "route", route, error) || !known_route(route) ||
        !required_string(value, "ester", ester, error) || !known_ester(ester) ||
        !required_number(value, "doseMG", dose, error) || dose < 0 ||
        dose > kDoseMax ||
        !required_integer(value, "createdAt", created, error) ||
        created < 0) {
        error = where + ": invalid template";
        return false;
    }
    if (!read_stamp(value, "updatedAt", now_ms, record.updated_at, error)) {
        error = where + ": " + error;
        return false;
    }
    const auto& extras = extras_object(value, issues, where);
    if (!checked_dump(extras, kMaxExtrasBytes, "extras", nullptr, error,
                      where)) {
        return false;
    }
    json payload{{"id", record.id},       {"name", name},
                 {"route", route},        {"ester", ester},
                 {"doseMG", dose},        {"extras", extras},
                 {"createdAt", created}};
    if (record.updated_at.has_value()) {
        payload["updatedAt"] = *record.updated_at;
    }
    record.mode = mode;
    record.payload_json = payload.dump();
    return true;
}

bool parse_quick(const json& value, Mode mode, std::int64_t now_ms,
                 JsonRecord& record, std::vector<std::string>& issues,
                 std::string& error, const std::string& where) {
    (void)now_ms;
    (void)issues;
    if (!value.is_object()) {
        error = where + ": quick dose must be an object";
        return false;
    }
    std::string route;
    std::string ester;
    double amount = 0;
    std::int64_t created = 0;
    if (!id_ok(value.value("id", json()), record.id) ||
        !required_string(value, "route", route, error) || !known_route(route) ||
        !required_string(value, "ester", ester, error) || !known_ester(ester) ||
        !required_number(value, "value", amount, error) || amount < 0 ||
        !required_integer(value, "createdAt", created, error) ||
        created < 0) {
        error = where + ": invalid quick dose";
        return false;
    }
    record.mode = mode;
    record.updated_at.reset();
    record.payload_json =
        json{{"id", record.id}, {"route", route}, {"ester", ester},
             {"value", amount}, {"createdAt", created}}
            .dump();
    return true;
}

bool parse_supply(const json& value, Mode mode, std::int64_t now_ms,
                  JsonRecord& record, std::vector<std::string>& issues,
                  std::string& error, const std::string& where) {
    (void)now_ms;
    (void)issues;
    if (!value.is_object()) {
        error = where + ": supply must be an object";
        return false;
    }
    std::string route;
    std::string ester;
    double count = 0;
    std::int64_t started = 0;
    if (!id_ok(value.value("id", json()), record.id) ||
        !required_string(value, "route", route, error) || !known_route(route) ||
        !required_string(value, "ester", ester, error) || !known_ester(ester) ||
        !required_number(value, "count", count, error) || count < 0 ||
        !required_integer(value, "startedAt", started, error) || started <= 0) {
        error = where + ": invalid supply";
        return false;
    }
    if (!value.contains("pack") || !value.at("pack").is_object()) {
        error = where + ": supply pack must be an object";
        return false;
    }
    const auto& pack = value.at("pack");
    for (auto it = pack.begin(); it != pack.end(); ++it) {
        if (it.key() != "kind" && it.key() != "ml" && it.key() != "mgPerMl" &&
            it.key() != "mg") {
            error = where + ": unknown supply pack field";
            return false;
        }
    }
    std::string kind;
    if (!pack.contains("kind") || !pack.at("kind").is_string()) {
        error = where + ": supply pack kind is missing";
        return false;
    }
    kind = pack.at("kind").get<std::string>();
    if (kind == "vial") {
        if (!pack.contains("ml") || !pack.at("ml").is_number() ||
            pack.at("ml").get<double>() <= 0 || !pack.contains("mgPerMl") ||
            !pack.at("mgPerMl").is_number() ||
            pack.at("mgPerMl").get<double>() <= 0) {
            error = where + ": invalid vial pack";
            return false;
        }
    } else if (kind == "pill" || kind == "pump" || kind == "sachet") {
        if (!pack.contains("mg") || !pack.at("mg").is_number() ||
            pack.at("mg").get<double>() <= 0) {
            error = where + ": invalid " + kind + " pack";
            return false;
        }
    } else if (kind != "patch" && kind != "bulk") {
        error = where + ": unknown supply pack kind";
        return false;
    }
    record.mode = mode;
    record.updated_at.reset();
    record.payload_json =
        json{{"id", record.id}, {"route", route}, {"ester", ester},
             {"pack", pack}, {"count", count}, {"startedAt", started}}
            .dump();
    return true;
}

bool parse_plan(const json& value, Mode mode, std::int64_t now_ms,
                JsonRecord& record, std::vector<std::string>& issues,
                std::string& error, const std::string& where) {
    (void)now_ms;
    (void)issues;
    if (!value.is_object()) {
        error = where + ": plan item must be an object";
        return false;
    }
    std::string route;
    std::string ester;
    double dose = 0;
    std::int64_t every_days = 0;
    std::int64_t times_per_day = 0;
    if (!id_ok(value.value("id", json()), record.id) ||
        !required_string(value, "route", route, error) || !known_route(route) ||
        !required_string(value, "ester", ester, error) || !known_ester(ester) ||
        !required_number(value, "doseMG", dose, error) || dose < 0 ||
        dose > kDoseMax ||
        !required_integer(value, "everyDays", every_days, error) ||
        every_days < 1 || every_days > 3650 ||
        !required_integer(value, "timesPerDay", times_per_day, error)) {
        error = where + ": invalid plan item";
        return false;
    }
    int times = static_cast<int>(times_per_day);
    if (times < 1) {
        times = 1;
    } else if (times > 24) {
        times = 24;
    }
    if (every_days > 1) {
        times = 1;
    }
    const auto& extras = extras_object(value, issues, where);
    if (!checked_dump(extras, kMaxExtrasBytes, "extras", nullptr, error,
                      where)) {
        return false;
    }
    record.mode = mode;
    record.updated_at.reset();
    record.payload_json =
        json{{"id", record.id}, {"route", route}, {"ester", ester},
             {"doseMG", dose}, {"extras", extras},
             {"everyDays", every_days}, {"timesPerDay", times}}
            .dump();
    return true;
}

std::map<std::string, std::int64_t> parse_deletions(
    const json& value, std::int64_t now_ms, std::vector<std::string>& issues,
    std::string& error, const std::string& where) {
    std::map<std::string, std::int64_t> result;
    if (!value.is_object()) {
        error = where + ": deletions must be an object";
        return result;
    }
    for (const auto& _entry : value.items()) {
        const std::string id = canonical_uuid(_entry.key());
        const auto& stamp_value = _entry.value();
        if (id.empty() || contains(kForbiddenIds, _entry.key())) {
            error = where + ": deletion id must be a UUID";
            return {};
        }
        if (!stamp_value.is_number() || !finite(stamp_value.get<double>())) {
            error = where + ": deletion stamp must be finite";
            return {};
        }
        const double raw = stamp_value.get<double>();
        if (raw <= 0 || raw > static_cast<double>(now_ms + kClockSkewMs)) {
            issues.push_back(where + ": dropping out-of-range deletion " + id);
            continue;
        }
        const auto stamp = static_cast<std::int64_t>(raw);
        if (now_ms - stamp >= kTombstoneTtlMs) {
            issues.push_back(where + ": dropping expired deletion " + id);
            continue;
        }
        result[id] = std::max(result[id], stamp);
    }
    if (result.size() > kTombstoneMaxPerKind) {
        std::vector<std::pair<std::int64_t, std::string>> ordered;
        ordered.reserve(result.size());
        for (const auto& entry : result) {
            ordered.emplace_back(entry.second, entry.first);
        }
        std::sort(ordered.begin(), ordered.end(),
                  [](const std::pair<std::int64_t, std::string>& left,
                     const std::pair<std::int64_t, std::string>& right) {
                      return left.first > right.first;
                  });
        result.clear();
        for (std::size_t i = 0; i < kTombstoneMaxPerKind; ++i) {
            result[ordered[i].second] = ordered[i].first;
        }
        issues.push_back(where + ": dropped tombstones beyond the 5000 cap");
    }
    return result;
}

ParsedBundle parse_bundle(const json& root, std::int64_t now_ms) {
    ParsedBundle parsed;
    if (!root.is_object()) {
        parsed.errors.push_back("backup root must be an object");
        return parsed;
    }
    if (root.value("format", std::string()) != kFormat) {
        parsed.errors.push_back("unsupported backup format");
    }
    if (!root.contains("formatVersion") || !root.at("formatVersion").is_number() ||
        root.at("formatVersion").get<int>() != kFormatVersion) {
        parsed.errors.push_back("unsupported backup formatVersion");
    }
    if (!root.contains("createdAt") || !root.at("createdAt").is_string()) {
        parsed.errors.push_back("missing createdAt");
    }
    if (!root.contains("mode") || !root.at("mode").is_string() ||
        !parse_mode(root.at("mode").get<std::string>()).has_value()) {
        parsed.errors.push_back("invalid mode");
    }
    if (!root.contains("modes") || !root.at("modes").is_object()) {
        parsed.errors.push_back("missing modes");
    }
    if (!parsed.errors.empty()) {
        return parsed;
    }

    for (const auto mode : {Mode::Transfem, Mode::Transmasc}) {
        ParsedMode data;
        data.key = mode_key(mode);
        const auto& modes = root.at("modes");
        if (!modes.contains(data.key) || !modes.at(data.key).is_object()) {
            parsed.missing.push_back(data.key);
            parsed.modes[data.key] = std::move(data);
            continue;
        }
        const auto& block = modes.at(data.key);
        ParseArrayFn parse_array{block, mode, now_ms, parsed, data.key};


        parse_array("events", parse_event, data.events, data.events_present,
                    data.blocked);
        parse_array("labResults", parse_lab, data.labs, data.labs_present,
                    data.blocked);
        parse_array("doseTemplates", parse_template, data.templates,
                    data.templates_present, data.blocked);
        parse_array("quickDoses", parse_quick, data.quick, data.quick_present,
                    data.blocked);
        parse_array("supplies", parse_supply, data.supplies,
                    data.supplies_present, data.blocked);
        parse_array("plan", parse_plan, data.plan, data.plan_present,
                    data.blocked);

        data.deletions_present = block.contains("deletions");
        if (data.deletions_present && block.at("deletions").is_object()) {
            const auto& deletions = block.at("deletions");
            std::string error;
            if (deletions.contains("events")) {
                data.deletion_events =
                    parse_deletions(deletions.at("events"), now_ms,
                                    parsed.issues, error, data.key + ".deletions.events");
            }
            if (deletions.contains("labResults")) {
                std::string lab_error;
                data.deletion_labs =
                    parse_deletions(deletions.at("labResults"), now_ms,
                                    parsed.issues, lab_error,
                                    data.key + ".deletions.labResults");
                if (!lab_error.empty()) {
                    error = lab_error;
                }
            }
            if (deletions.contains("doseTemplates")) {
                std::string template_error;
                data.deletion_templates =
                    parse_deletions(deletions.at("doseTemplates"), now_ms,
                                    parsed.issues, template_error,
                                    data.key + ".deletions.doseTemplates");
                if (!template_error.empty()) {
                    error = template_error;
                }
            }
            if (!error.empty()) {
                data.blocked.insert(data.key + ".deletions");
            }
        } else if (data.deletions_present) {
            data.blocked.insert(data.key + ".deletions");
        } else {
            parsed.missing.push_back(data.key + ".deletions");
        }

        parsed.modes[data.key] = std::move(data);
    }

    if (root.contains("weight") && !root.at("weight").is_null()) {
        parsed.weight_present = true;
        if (!root.at("weight").is_number()) {
            parsed.errors.push_back("weight must be a number");
        } else {
            parsed.weight = root.at("weight").get<double>();
            if (!finite(parsed.weight) || parsed.weight < kWeightMin ||
                parsed.weight > kWeightMax) {
                parsed.errors.push_back("weight is out of range");
            }
        }
        std::string error;
        if (!read_stamp(root, "weightUpdatedAt", now_ms, parsed.weight_stamp,
                        error)) {
            parsed.errors.push_back(error);
        }
    }
    if (root.contains("birthYear") && !root.at("birthYear").is_null()) {
        parsed.birth_present = true;
        if (!root.at("birthYear").is_number()) {
            parsed.errors.push_back("birthYear must be a number");
        } else {
            parsed.birth_year = root.at("birthYear").get<int>();
            if (parsed.birth_year < 1900 || parsed.birth_year > 2200) {
                parsed.errors.push_back("birthYear is out of range");
            }
        }
        std::string error;
        if (!read_stamp(root, "birthYearUpdatedAt", now_ms, parsed.birth_stamp,
                        error)) {
            parsed.errors.push_back(error);
        }
    }
    if (root.contains("pkParams")) {
        parsed.pk_present = true;
        parsed.pk_null = root.at("pkParams").is_null();
        if (!parsed.pk_null) {
            if (!root.at("pkParams").is_object()) {
                parsed.errors.push_back("pkParams must be an object or null");
            } else {
                std::string pk_text;
                std::string pk_error;
                if (!checked_dump(root.at("pkParams"), kMaxPkParamsBytes,
                                  "pkParams", &pk_text, pk_error, "pkParams")) {
                    parsed.errors.push_back(pk_error);
                } else {
                    parsed.pk_json = std::move(pk_text);
                }
            }
        }
        std::string error;
        if (!read_stamp(root, "pkParamsUpdatedAt", now_ms, parsed.pk_stamp,
                        error)) {
            parsed.errors.push_back(error);
        }
    }
    if (root.contains("calibration")) {
        parsed.calibration_present = true;
        if (!root.at("calibration").is_object()) {
            parsed.errors.push_back("calibration must be an object");
        } else {
            const auto& calibration = root.at("calibration");
            if (!calibration.contains("method") ||
                !calibration.at("method").is_string() ||
                !calibration.contains("historyMode") ||
                !calibration.at("historyMode").is_string()) {
                parsed.errors.push_back("invalid calibration");
            } else {
                parsed.calibration_method =
                    calibration.at("method").get<std::string>();
                parsed.calibration_history =
                    calibration.at("historyMode").get<std::string>();
                if (parsed.calibration_method == "average") {
                    parsed.calibration_method = "mipd";
                } else if (parsed.calibration_method == "adaptive") {
                    parsed.calibration_method = "ou_kalman";
                }
                if (!contains(kCalibrationMethods, parsed.calibration_method) ||
                    !contains(kHistoryModes, parsed.calibration_history)) {
                    parsed.errors.push_back("invalid calibration");
                }
            }
        }
    }
    if (root.contains("preferences") && root.at("preferences").is_object()) {
        for (const auto& _entry : root.at("preferences").items()) {
            const auto& key = _entry.key();
            const auto& value = _entry.value();
            if (!contains(kPreferences, key)) {
                parsed.issues.push_back("ignoring unknown preference " + key);
                continue;
            }
            std::string preference_text;
            std::string preference_error;
            if (!checked_dump(value, kMaxPreferenceBytes, "preference",
                              &preference_text, preference_error,
                              "preferences." + key)) {
                parsed.errors.push_back(preference_error);
                continue;
            }
            parsed.preferences[key] = std::move(preference_text);
        }
    }
    {
        std::set<std::string> seen_ids;
        const auto note_duplicate = [&](const std::string& id,
                                        const std::string& category) {
            if (!seen_ids.insert(id).second) {
                parsed.errors.push_back(
                    category + ": duplicate id across backup");
            }
        };
        for (const auto& _entry : parsed.modes) {
            const auto& key = _entry.first;
            const auto& mode_data = _entry.second;
            for (const auto& record : mode_data.events) {
                note_duplicate(record.id, key + ".events");
            }
            for (const auto& record : mode_data.labs) {
                note_duplicate(record.id, key + ".labResults");
            }
            for (const auto& record : mode_data.templates) {
                note_duplicate(record.id, key + ".doseTemplates");
            }
            for (const auto& record : mode_data.quick) {
                note_duplicate(record.id, key + ".quickDoses");
            }
            for (const auto& record : mode_data.supplies) {
                note_duplicate(record.id, key + ".supplies");
            }
            for (const auto& record : mode_data.plan) {
                note_duplicate(record.id, key + ".plan");
            }
        }
    }
    parsed.valid = parsed.errors.empty();
    return parsed;
}

struct VaultRepositories {
    using Store = VaultStore;
    using Settings = VaultSettingsRepository;
    using Preferences = VaultPreferencesRepository;
    using Tombstones = VaultTombstoneRepository;
    using Events = VaultDoseEventRepository;
    using Labs = VaultLabResultRepository;
    using JsonRecords = VaultJsonRecordRepository;
};

template <typename Repositories>
LocalState load_local(typename Repositories::Store& store) {
    using SettingsRepo = typename Repositories::Settings;
    using PreferencesRepo = typename Repositories::Preferences;
    using TombstoneRepo = typename Repositories::Tombstones;
    using EventRepo = typename Repositories::Events;
    using LabRepo = typename Repositories::Labs;
    using JsonRepo = typename Repositories::JsonRecords;

    LocalState state;
    state.settings = SettingsRepo(store).get();
    state.preferences = PreferencesRepo(store).list();
    state.tombstones = TombstoneRepo(store).list();
    for (const auto mode : {Mode::Transfem, Mode::Transmasc}) {
        const auto key = mode_key(mode);
        state.events[key] = EventRepo(store).list(mode);
        state.labs[key] = LabRepo(store).list(mode);
        state.templates[key] =
            JsonRepo(store, JsonRecordKind::DoseTemplate).list(mode);
        state.quick[key] =
            JsonRepo(store, JsonRecordKind::QuickDose).list(mode);
        state.supplies[key] =
            JsonRepo(store, JsonRecordKind::Supply).list(mode);
        state.plan[key] =
            JsonRepo(store, JsonRecordKind::PlanItem).list(mode);
    }
    return state;
}

std::string content_fingerprint(const DoseEvent& event) {
    return json{{"route", event.route},
                {"ester", event.ester},
                {"doseMG", event.dose_mg},
                {"timeH", event.time_h},
                {"extras", parse_stored_json(event.extras_json)}}
        .dump();
}

std::string content_fingerprint(const LabResult& lab) {
    return json{{"unit", lab.unit},
                {"concValue", lab.value},
                {"timeH", lab.time_h},
                {"assay", lab.assay}}
        .dump();
}

std::string content_fingerprint(const JsonRecord& record) {
    json value = parse_stored_json(record.payload_json);
    value.erase("mode");
    return canonical(value);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
template <typename T, typename StampFn, typename FingerprintFn>
void merge_stamped(std::vector<T>& local, const std::vector<T>& incoming,
                   std::map<std::string, std::int64_t>& tombstones,
                   std::map<std::string, T>& by_id, StampFn stamp,
                   FingerprintFn fingerprint, BackupStats& stats,
                   std::vector<std::string>& removed_ids,
                   bool& blocked) {
    for (auto it = local.begin(); it != local.end();) {
        if (tombstones.count(it->id) != 0) {
            removed_ids.push_back(it->id);
            by_id.erase(it->id);
            ++stats.removed;
            it = local.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& record : incoming) {
        const auto tomb = tombstones.find(record.id);
        if (tomb != tombstones.end()) {
            const auto record_stamp = stamp(record);
            if (!record_stamp.has_value() || *record_stamp <= tomb->second) {
                ++stats.skipped;
                continue;
            }
            tombstones.erase(tomb);
        }
        const auto found = by_id.find(record.id);
        if (found == by_id.end()) {
            local.push_back(record);
            by_id[record.id] = record;
            ++stats.added;
            continue;
        }
        const auto local_stamp = stamp(found->second);
        const auto incoming_stamp = stamp(record);
        if (!local_stamp.has_value() || !incoming_stamp.has_value()) {
            blocked = true;
            return;
        }
        if (*incoming_stamp > *local_stamp) {
            found->second = record;
            ++stats.updated;
        } else if (*incoming_stamp < *local_stamp ||
                   fingerprint(found->second) == fingerprint(record)) {
            ++stats.skipped;
        } else {
            blocked = true;
            return;
        }
    }
    local.clear();
    local.reserve(by_id.size());
    for (const auto& _entry : by_id) { const auto& id = _entry.first; const auto& record = _entry.second;
        (void)id;
        local.push_back(record);
    }
}

// Applies one kind's incoming deletions once.  The upstream format repeats the
// same global deletion map under both mode blocks; applying it per mode lets a
// blocked category in one mode be re-applied by the other mode's copy.
template <typename Record, typename StampFn>
void apply_incoming_deletions(
    const std::map<std::string, std::int64_t>& incoming,
    std::vector<Record>& first, std::vector<Record>& second, StampFn stamp,
    std::map<std::string, std::int64_t>& tombstones, BackupStats& stats,
    std::vector<std::string>& removed_ids) {
    const auto has_newer = [&](const std::vector<Record>& records,
                               const std::string& id,
                               std::int64_t deleted_at) {
        for (const auto& record : records) {
            if (record.id != id) {
                continue;
            }
            const auto record_stamp = stamp(record);
            if (record_stamp.has_value() && *record_stamp > deleted_at) {
                return true;
            }
        }
        return false;
    };
    for (const auto& entry : incoming) {
        const std::string& id = entry.first;
        const std::int64_t deleted_at = entry.second;
        if (has_newer(first, id, deleted_at) ||
            has_newer(second, id, deleted_at)) {
            continue;
        }
        tombstones[id] = std::max(tombstones[id], deleted_at);
        bool removed_any = false;
        for (auto* records : {&first, &second}) {
            const auto before = records->size();
            records->erase(
                std::remove_if(records->begin(), records->end(),
                               [&](const Record& record) {
                                   return record.id == id;
                               }),
                records->end());
            const auto removed = before - records->size();
            if (removed != 0) {
                stats.removed += removed;
                removed_any = true;
            }
        }
        if (removed_any) {
            removed_ids.push_back(id);
        }
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void merge_events(ParsedMode& incoming, const std::string& key,
                  MergedState& state, std::map<std::string, std::int64_t>& tomb,
                  BackupStats& stats, std::vector<std::string>& removed_ids,
                  bool& blocked) {
    if (incoming.blocked.count(key + ".events") != 0) {
        state.preview.blocked.push_back(key + ".events");
        return;
    }
    std::map<std::string, DoseEvent> by_id;
    for (const auto& record : state.events[key]) {
        by_id[record.id] = record;
    }
    merge_stamped(state.events[key], incoming.events, tomb, by_id,
                  [](const DoseEvent& value) { return value.updated_at; },
                  [](const DoseEvent& value) {
                      return content_fingerprint(value);
                  },
                  stats, removed_ids, blocked);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void merge_labs(ParsedMode& incoming, const std::string& key,
                MergedState& state, std::map<std::string, std::int64_t>& tomb,
                BackupStats& stats, std::vector<std::string>& removed_ids,
                bool& blocked) {
    if (incoming.blocked.count(key + ".labResults") != 0) {
        state.preview.blocked.push_back(key + ".labResults");
        return;
    }
    std::map<std::string, LabResult> by_id;
    for (const auto& record : state.labs[key]) {
        by_id[record.id] = record;
    }
    merge_stamped(state.labs[key], incoming.labs, tomb, by_id,
                  [](const LabResult& value) { return value.updated_at; },
                  [](const LabResult& value) {
                      return content_fingerprint(value);
                  },
                  stats, removed_ids, blocked);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void merge_templates(ParsedMode& incoming, const std::string& key,
                     MergedState& state,
                     std::map<std::string, std::int64_t>& tomb,
                     BackupStats& stats, std::vector<std::string>& removed_ids,
                     bool& blocked) {
    if (incoming.blocked.count(key + ".doseTemplates") != 0) {
        state.preview.blocked.push_back(key + ".doseTemplates");
        return;
    }
    std::map<std::string, JsonRecord> by_id;
    for (const auto& record : state.templates[key]) {
        by_id[record.id] = record;
    }
    merge_stamped(state.templates[key], incoming.templates, tomb, by_id,
                  [](const JsonRecord& value) { return value.updated_at; },
                  [](const JsonRecord& value) {
                      return content_fingerprint(value);
                  },
                  stats, removed_ids, blocked);
}

void merge_unstamped(std::vector<JsonRecord>& local,
                     const std::vector<JsonRecord>& incoming,
                     std::size_t& added, std::vector<std::string>& blocked,
                     const std::string& category) {
    std::set<std::string> ids;
    for (const auto& record : local) {
        ids.insert(record.id);
    }
    for (const auto& record : incoming) {
        if (ids.count(record.id) != 0) {
            blocked.push_back(category);
            return;
        }
    }
    for (const auto& record : incoming) {
        local.push_back(record);
        ids.insert(record.id);
        ++added;
    }
}

template <typename Repositories>
MergedState merge_bundle(typename Repositories::Store& store,
                         const ParsedBundle& parsed, std::int64_t now_ms) {
    using SettingsRepo = typename Repositories::Settings;
    using PreferencesRepo = typename Repositories::Preferences;
    using TombstoneRepo = typename Repositories::Tombstones;
    using EventRepo = typename Repositories::Events;
    using LabRepo = typename Repositories::Labs;
    using JsonRepo = typename Repositories::JsonRecords;

    MergedState state;
    state.settings = SettingsRepo(store).get();
    for (const auto& preference : PreferencesRepo(store).list()) {
        state.preferences[preference.key] = preference;
    }
    for (const auto mode : {Mode::Transfem, Mode::Transmasc}) {
        const auto key = mode_key(mode);
        state.events[key] = EventRepo(store).list(mode);
        state.labs[key] = LabRepo(store).list(mode);
        state.templates[key] =
            JsonRepo(store, JsonRecordKind::DoseTemplate).list(mode);
        state.quick[key] =
            JsonRepo(store, JsonRecordKind::QuickDose).list(mode);
        state.supplies[key] =
            JsonRepo(store, JsonRecordKind::Supply).list(mode);
        state.plan[key] =
            JsonRepo(store, JsonRecordKind::PlanItem).list(mode);
    }
    state.tombstones.clear();
    for (const auto& tombstone : TombstoneRepo(store).list()) {
        if (now_ms - tombstone.deleted_at < kTombstoneTtlMs) {
            state.tombstones[tombstone.kind][tombstone.record_id] =
                std::max(state.tombstones[tombstone.kind][tombstone.record_id],
                         tombstone.deleted_at);
        }
    }

    state.preview.ok = parsed.valid;
    state.preview.errors = parsed.errors;
    state.preview.issues = parsed.issues;
    state.preview.missing = parsed.missing;

    std::set<std::string> blocked_kinds;
    for (const auto mode : {Mode::Transfem, Mode::Transmasc}) {
        const auto key = mode_key(mode);
        auto incoming = parsed.modes.at(key);
        std::size_t added = 0;
        std::size_t updated = 0;
        std::size_t skipped = 0;
        std::size_t removed = 0;
        std::vector<std::string> removed_ids;
        const auto note_blocked = [](std::vector<std::string>& blocked_categories,
                                     const std::string& category) {
            if (std::find(blocked_categories.begin(),
                          blocked_categories.end(),
                          category) == blocked_categories.end()) {
                blocked_categories.push_back(category);
            }
        };

        auto event_tomb_before = state.tombstones["events"];
        const auto event_stats_before = state.preview.stats;
        const auto event_removed_before = removed_ids.size();
        bool events_blocked = false;
        auto& event_tomb = state.tombstones["events"];
        std::map<std::string, DoseEvent> event_by_id;
        for (const auto& record : state.events[key]) {
            event_by_id[record.id] = record;
        }
        merge_events(incoming, key, state, event_tomb, state.preview.stats,
                     removed_ids, events_blocked);
        if (events_blocked) {
            state.events[key] = std::vector<DoseEvent>{};
            for (const auto& _entry : event_by_id) { const auto& id = _entry.first; const auto& record = _entry.second;
                (void)id;
                state.events[key].push_back(record);
            }
            state.tombstones["events"] = event_tomb_before;
            state.preview.stats = event_stats_before;
            removed_ids.resize(event_removed_before);
            note_blocked(state.preview.blocked, key + ".events");
        }
        if (events_blocked ||
            incoming.blocked.count(key + ".events") != 0) {
            blocked_kinds.insert("events");
        }

        auto lab_tomb_before = state.tombstones["labResults"];
        const auto lab_stats_before = state.preview.stats;
        const auto lab_removed_before = removed_ids.size();
        bool labs_blocked = false;
        auto& lab_tomb = state.tombstones["labResults"];
        std::map<std::string, LabResult> lab_by_id;
        for (const auto& record : state.labs[key]) {
            lab_by_id[record.id] = record;
        }
        merge_labs(incoming, key, state, lab_tomb, state.preview.stats,
                   removed_ids, labs_blocked);
        if (labs_blocked) {
            state.labs[key] = std::vector<LabResult>{};
            for (const auto& _entry : lab_by_id) { const auto& id = _entry.first; const auto& record = _entry.second;
                (void)id;
                state.labs[key].push_back(record);
            }
            state.tombstones["labResults"] = lab_tomb_before;
            state.preview.stats = lab_stats_before;
            removed_ids.resize(lab_removed_before);
            note_blocked(state.preview.blocked, key + ".labResults");
        }
        if (labs_blocked ||
            incoming.blocked.count(key + ".labResults") != 0) {
            blocked_kinds.insert("labResults");
        }

        auto template_tomb_before = state.tombstones["doseTemplates"];
        const auto template_stats_before = state.preview.stats;
        const auto template_removed_before = removed_ids.size();
        bool templates_blocked = false;
        auto& template_tomb = state.tombstones["doseTemplates"];
        std::map<std::string, JsonRecord> template_by_id;
        for (const auto& record : state.templates[key]) {
            template_by_id[record.id] = record;
        }
        merge_templates(incoming, key, state, template_tomb,
                        state.preview.stats, removed_ids, templates_blocked);
        if (templates_blocked) {
            state.templates[key] = std::vector<JsonRecord>{};
            for (const auto& _entry : template_by_id) { const auto& id = _entry.first; const auto& record = _entry.second;
                (void)id;
                state.templates[key].push_back(record);
            }
            state.tombstones["doseTemplates"] = template_tomb_before;
            state.preview.stats = template_stats_before;
            removed_ids.resize(template_removed_before);
            note_blocked(state.preview.blocked, key + ".doseTemplates");
        }
        if (templates_blocked ||
            incoming.blocked.count(key + ".doseTemplates") != 0) {
            blocked_kinds.insert("doseTemplates");
        }

        if (incoming.blocked.count(key + ".quickDoses") == 0) {
            merge_unstamped(state.quick[key], incoming.quick, added,
                            state.preview.blocked, key + ".quickDoses");
        } else {
            state.preview.blocked.push_back(key + ".quickDoses");
        }
        if (incoming.blocked.count(key + ".supplies") == 0) {
            merge_unstamped(state.supplies[key], incoming.supplies, added,
                            state.preview.blocked, key + ".supplies");
        } else {
            state.preview.blocked.push_back(key + ".supplies");
        }
        if (incoming.blocked.count(key + ".plan") == 0) {
            merge_unstamped(state.plan[key], incoming.plan, added,
                            state.preview.blocked, key + ".plan");
        } else {
            state.preview.blocked.push_back(key + ".plan");
        }

        state.preview.stats.added += added;
        state.preview.stats.updated += updated;
        state.preview.stats.skipped += skipped;
        state.preview.stats.removed += removed;
        state.preview.removed_ids.insert(state.preview.removed_ids.end(),
                                         removed_ids.begin(), removed_ids.end());
    }

    // Incoming deletions are a global map repeated under both mode blocks.
    // Apply each kind once, and only when neither mode blocked that category.
    {
        std::map<std::string, std::int64_t> incoming_events;
        std::map<std::string, std::int64_t> incoming_labs;
        std::map<std::string, std::int64_t> incoming_templates;
        for (const auto mode : {Mode::Transfem, Mode::Transmasc}) {
            const auto& data = parsed.modes.at(mode_key(mode));
            for (const auto& entry : data.deletion_events) {
                incoming_events[entry.first] =
                    std::max(incoming_events[entry.first], entry.second);
            }
            for (const auto& entry : data.deletion_labs) {
                incoming_labs[entry.first] =
                    std::max(incoming_labs[entry.first], entry.second);
            }
            for (const auto& entry : data.deletion_templates) {
                incoming_templates[entry.first] =
                    std::max(incoming_templates[entry.first], entry.second);
            }
        }
        if (blocked_kinds.count("events") == 0) {
            apply_incoming_deletions(
                incoming_events, state.events[mode_key(Mode::Transfem)],
                state.events[mode_key(Mode::Transmasc)],
                [](const DoseEvent& value) { return value.updated_at; },
                state.tombstones["events"], state.preview.stats,
                state.preview.removed_ids);
        }
        if (blocked_kinds.count("labResults") == 0) {
            apply_incoming_deletions(
                incoming_labs, state.labs[mode_key(Mode::Transfem)],
                state.labs[mode_key(Mode::Transmasc)],
                [](const LabResult& value) { return value.updated_at; },
                state.tombstones["labResults"], state.preview.stats,
                state.preview.removed_ids);
        }
        if (blocked_kinds.count("doseTemplates") == 0) {
            apply_incoming_deletions(
                incoming_templates,
                state.templates[mode_key(Mode::Transfem)],
                state.templates[mode_key(Mode::Transmasc)],
                [](const JsonRecord& value) { return value.updated_at; },
                state.tombstones["doseTemplates"], state.preview.stats,
                state.preview.removed_ids);
        }
    }

    // Scalars.
    if (parsed.weight_present) {
        if (!state.settings.body_weight_kg.has_value()) {
            state.settings.body_weight_kg = parsed.weight;
            state.settings.weight_updated_at = parsed.weight_stamp;
        } else {
            const auto local_stamp_value =
                state.settings.weight_updated_at.value_or(0);
            const auto incoming_stamp_value = parsed.weight_stamp.value_or(1);
            if (incoming_stamp_value > local_stamp_value) {
                state.settings.body_weight_kg = parsed.weight;
                state.settings.weight_updated_at = parsed.weight_stamp;
            } else if (incoming_stamp_value == local_stamp_value) {
                const auto local_text =
                    std::to_string(*state.settings.body_weight_kg);
                const auto incoming_text = std::to_string(parsed.weight);
                if (incoming_text > local_text) {
                    state.settings.body_weight_kg = parsed.weight;
                    state.settings.weight_updated_at = parsed.weight_stamp;
                }
            }
        }
    }
    if (parsed.birth_present) {
        if (!state.settings.birth_year.has_value()) {
            state.settings.birth_year = parsed.birth_year;
            state.settings.birth_year_updated_at = parsed.birth_stamp;
        } else {
            const auto local_stamp_value =
                state.settings.birth_year_updated_at.value_or(0);
            const auto incoming_stamp_value = parsed.birth_stamp.value_or(1);
            if (incoming_stamp_value > local_stamp_value) {
                state.settings.birth_year = parsed.birth_year;
                state.settings.birth_year_updated_at = parsed.birth_stamp;
            }
        }
    }
    if (parsed.pk_present) {
        const auto local_present = state.settings.pk_params_json.has_value();
        const auto local_stamp_value =
            state.settings.pk_params_updated_at.value_or(0);
        const auto incoming_stamp_value = parsed.pk_stamp.value_or(1);
        if (!local_present || incoming_stamp_value > local_stamp_value) {
            if (parsed.pk_null) {
                state.settings.pk_params_json.reset();
            } else {
                state.settings.pk_params_json = parsed.pk_json;
            }
            state.settings.pk_params_updated_at = parsed.pk_stamp;
        }
    }
    if (parsed.calibration_present) {
        state.settings.calibration_method = parsed.calibration_method;
        state.settings.calibration_history_mode = parsed.calibration_history;
    }
    state.settings.updated_at = now_ms;
    for (const auto& _entry : parsed.preferences) { const auto& key = _entry.first; const auto& value = _entry.second;
        const auto existing = state.preferences.find(key);
        if (existing == state.preferences.end() ||
            existing->second.value_json != value) {
            state.preferences[key] = Preference{key, value, now_ms};
        }
    }
    return state;
}

json event_json(const DoseEvent& event) {
    json value{{"id", event.id},
               {"route", event.route},
               {"ester", event.ester},
               {"timeH", event.time_h},
               {"doseMG", event.dose_mg},
               {"extras", json::parse(event.extras_json)},
               {"createdAt", event.created_at}};
    if (event.updated_at.has_value()) {
        value["updatedAt"] =
            *event.updated_at > 0 ? *event.updated_at : std::int64_t{1};
    }
    return value;
}

json lab_json(const LabResult& lab) {
    json value{{"id", lab.id},        {"timeH", lab.time_h},
               {"concValue", lab.value}, {"unit", lab.unit},
               {"assay", lab.assay},     {"createdAt", lab.created_at}};
    if (lab.updated_at.has_value()) {
        value["updatedAt"] =
            *lab.updated_at > 0 ? *lab.updated_at : std::int64_t{1};
    }
    return value;
}

json record_json(const JsonRecord& record) {
    json value = parse_stored_json(record.payload_json);
    value.erase("mode");
    if (record.updated_at.has_value()) {
        value["updatedAt"] =
            *record.updated_at > 0 ? *record.updated_at : std::int64_t{1};
    }
    return value;
}

template <typename Repositories>
void write_merged_state(typename Repositories::Store& store,
                        const MergedState& merged) {
    using SettingsRepo = typename Repositories::Settings;
    using PreferencesRepo = typename Repositories::Preferences;
    using TombstoneRepo = typename Repositories::Tombstones;
    using EventRepo = typename Repositories::Events;
    using LabRepo = typename Repositories::Labs;
    using JsonRepo = typename Repositories::JsonRecords;

    SettingsRepo(store).save(merged.settings);
    EventRepo events(store);
    for (const auto& _entry : merged.events) { const auto& key = _entry.first; const auto& records = _entry.second;
        (void)key;
        for (const auto& record : records) {
            events.upsert(record);
        }
    }
    LabRepo labs(store);
    for (const auto& _entry : merged.labs) { const auto& key = _entry.first; const auto& records = _entry.second;
        (void)key;
        for (const auto& record : records) {
            labs.upsert(record);
        }
    }
    const auto apply_json = [&](const std::map<std::string,
                                               std::vector<JsonRecord>>& table,
                                JsonRecordKind kind) {
        JsonRepo repository(store, kind);
        for (const auto& _entry : table) { const auto& key = _entry.first; const auto& records = _entry.second;
            (void)key;
            for (const auto& record : records) {
                repository.upsert(record);
            }
        }
    };
    apply_json(merged.templates, JsonRecordKind::DoseTemplate);
    apply_json(merged.quick, JsonRecordKind::QuickDose);
    apply_json(merged.supplies, JsonRecordKind::Supply);
    apply_json(merged.plan, JsonRecordKind::PlanItem);
    TombstoneRepo(store).record_many(merged.tombstones);
    PreferencesRepo preferences(store);
    for (const auto& _entry : merged.preferences) { const auto& key = _entry.first; const auto& preference = _entry.second;
        (void)key;
        preferences.set(preference);
    }
}

}  // namespace

namespace {

json build_export(const LocalState& state, std::int64_t now_ms) {
    json root{{"format", kFormat},
              {"formatVersion", kFormatVersion},
              {"createdAt", iso_utc(now_ms)},
              {"mode", "transfem"},
              {"modes", json::object()}};
    if (state.settings.body_weight_kg.has_value()) {
        root["weight"] = *state.settings.body_weight_kg;
        if (state.settings.weight_updated_at.has_value() &&
            *state.settings.weight_updated_at > 0) {
            root["weightUpdatedAt"] = *state.settings.weight_updated_at;
        }
    }
    if (state.settings.birth_year.has_value()) {
        root["birthYear"] = *state.settings.birth_year;
        if (state.settings.birth_year_updated_at.has_value() &&
            *state.settings.birth_year_updated_at > 0) {
            root["birthYearUpdatedAt"] = *state.settings.birth_year_updated_at;
        }
    }
    if (state.settings.pk_params_json.has_value()) {
        root["pkParams"] = parse_stored_json(*state.settings.pk_params_json);
        if (state.settings.pk_params_updated_at.has_value() &&
            *state.settings.pk_params_updated_at > 0) {
            root["pkParamsUpdatedAt"] = *state.settings.pk_params_updated_at;
        }
    }
    root["calibration"] = {{"method", state.settings.calibration_method},
                           {"historyMode",
                            state.settings.calibration_history_mode}};
    json preferences = json::object();
    for (const auto& preference : state.preferences) {
        if (contains(kPreferences, preference.key)) {
            preferences[preference.key] = parse_stored_json(
                preference.value_json);
        }
    }
    root["preferences"] = std::move(preferences);

    std::map<std::string, std::map<std::string, std::int64_t>> tombstones;
    for (const auto& tombstone : state.tombstones) {
        if (now_ms - tombstone.deleted_at < kTombstoneTtlMs) {
            tombstones[tombstone.kind][tombstone.record_id] =
                std::max(tombstones[tombstone.kind][tombstone.record_id],
                         tombstone.deleted_at);
        }
    }

    for (const auto mode : {Mode::Transfem, Mode::Transmasc}) {
        const auto key = mode_key(mode);
        json block;
        auto& events = block["events"];
        events = json::array();
        for (const auto& record : state.events.at(key)) {
            events.push_back(event_json(record));
        }
        auto& labs = block["labResults"];
        labs = json::array();
        for (const auto& record : state.labs.at(key)) {
            labs.push_back(lab_json(record));
        }
        auto& templates = block["doseTemplates"];
        templates = json::array();
        for (const auto& record : state.templates.at(key)) {
            templates.push_back(record_json(record));
        }
        auto& quick = block["quickDoses"];
        quick = json::array();
        for (const auto& record : state.quick.at(key)) {
            quick.push_back(record_json(record));
        }
        auto& supplies = block["supplies"];
        supplies = json::array();
        for (const auto& record : state.supplies.at(key)) {
            supplies.push_back(record_json(record));
        }
        auto& plan = block["plan"];
        plan = json::array();
        for (const auto& record : state.plan.at(key)) {
            plan.push_back(record_json(record));
        }
        block["deletions"] = json::object();
        for (const auto& _entry : tombstones) { const auto& kind = _entry.first; const auto& records = _entry.second;
            json map = json::object();
            for (const auto& _entry : records) { const auto& id = _entry.first; const auto& stamp = _entry.second;
                map[id] = stamp;
            }
            block["deletions"][kind] = std::move(map);
        }
        root["modes"][key] = std::move(block);
    }
    return root;
}

struct BackupInput {
    int fd;
    std::size_t size;
    BackupInput(int f = -1, std::size_t s = 0) : fd(f), size(s) {}
};

struct CloseFd {
    int fd = -1;
    CloseFd(int f = -1) : fd(f) {}
    ~CloseFd() {
        if (fd >= 0) {
            (void)::close(fd);
        }
    }
};

BackupInput open_backup_input(const oyama::fs::path& path) {
    int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        throw Error("could not open backup: " + path.string() + ": " +
                    std::strerror(errno));
    }
    CloseFd guard{fd};

    struct stat metadata {};
    if (::fstat(fd, &metadata) != 0) {
        throw Error("could not inspect backup: " + path.string() + ": " +
                    std::strerror(errno));
    }
    if (!S_ISREG(metadata.st_mode)) {
        throw Error("backup must be a regular file: " + path.string());
    }
    if (metadata.st_size < 0 ||
        static_cast<std::uintmax_t>(metadata.st_size) >
            kMaxBackupFileBytes) {
        throw Error("backup is too large: " + path.string());
    }
    const auto size = static_cast<std::size_t>(metadata.st_size);

    const int status = ::fcntl(fd, F_GETFL);
    if (status >= 0) {
        (void)::fcntl(fd, F_SETFL, status & ~O_NONBLOCK);
    }

    guard.fd = -1;
    return BackupInput{fd, size};
}

std::string read_backup_file(const oyama::fs::path& path) {
    const auto input = open_backup_input(path);
    CloseFd guard{input.fd};

    std::string bytes;
    bytes.reserve(input.size);
    std::array<char, 64 * 1024> chunk{};
    std::size_t total = 0;
    for (;;) {
        const ssize_t count = ::read(input.fd, chunk.data(), chunk.size());
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw Error("could not read backup: " + path.string() + ": " +
                        std::strerror(errno));
        }
        if (count == 0) {
            break;
        }
        const auto amount = static_cast<std::size_t>(count);
        if (amount > kMaxBackupFileBytes - total) {
            // The file grew after fstat(); never allocate past the cap.
            throw Error("backup is too large: " + path.string());
        }
        bytes.append(chunk.data(), amount);
        total += amount;
    }
    return bytes;
}

json parse_backup_file(const oyama::fs::path& path,
                       oyama::string_view backup_phrase) {
    auto bytes = read_backup_file(path);
    std::string plaintext;
    if (is_encrypted_backup(bytes)) {
        if (backup_phrase.empty()) {
            throw Error("encrypted backup requires a backup phrase");
        }
        plaintext = decrypt_backup_json(bytes, backup_phrase);
    } else {
        plaintext = bytes;
    }
    struct Wipe {
        std::string& bytes;
        std::string& plaintext;
        ~Wipe() {
            wipe_string(bytes);
            wipe_string(plaintext);
        }
    } wipe{bytes, plaintext};
    if (plaintext.size() > kMaxBackupFileBytes) {
        throw Error("backup JSON is too large");
    }
    if (!depth_within(plaintext, kMaxBackupJsonDepth)) {
        throw Error("backup JSON is nested too deeply");
    }
    try {
        return json::parse(plaintext);
    } catch (const std::exception& error) {
        throw Error("could not parse backup: " + std::string(error.what()));
    }
}

void fill_counts(BackupPreview& preview, const ParsedBundle& parsed) {
    for (const auto& _entry : parsed.modes) { const auto& key = _entry.first; const auto& mode = _entry.second;
        auto& counts = preview.counts[key];
        counts.events = mode.events.size();
        counts.lab_results = mode.labs.size();
        counts.dose_templates = mode.templates.size();
        counts.quick_doses = mode.quick.size();
        counts.supplies = mode.supplies.size();
        counts.plan = mode.plan.size();
        counts.deletions =
            mode.deletion_events.size() + mode.deletion_labs.size() +
            mode.deletion_templates.size();
    }
}

void write_backup_file(const oyama::fs::path& path,
                       oyama::string_view contents) {
    validate_backup_size(contents.size());
    if (path.filename().empty()) {
        throw Error("could not write backup: destination has no file name: " +
                    path.string());
    }

    const auto parent =
        path.parent_path().empty() ? oyama::fs::path(".")
                                   : path.parent_path();

    struct stat existing {};
    if (::lstat(path.c_str(), &existing) == 0) {
        if (!S_ISREG(existing.st_mode)) {
            throw Error("could not write backup: destination is not a regular "
                        "file: " +
                        path.string());
        }
    } else if (errno != ENOENT) {
        throw Error("could not write backup: " + path.string() + ": " +
                    std::strerror(errno));
    }

    std::string pattern =
        (parent / (path.filename().string() + ".tmp.XXXXXX")).string();
    std::vector<char> pattern_buffer(pattern.begin(), pattern.end());
    pattern_buffer.push_back('\0');

    int fd = ::mkstemp(pattern_buffer.data());
    if (fd < 0) {
        throw Error("could not write backup: " + path.string() + ": " +
                    std::strerror(errno));
    }
    const std::string temp_path(pattern_buffer.data());

    auto remove_temp = [&]() {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        ::unlink(temp_path.c_str());
    };

    if (::fchmod(fd, 0600) != 0) {
        const int error = errno;
        remove_temp();
        throw Error("could not secure backup file: " + path.string() + ": " +
                    std::strerror(error));
    }

    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto remaining = contents.size() - offset;
        const auto chunk = std::min<std::size_t>(
            remaining,
            static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        const ssize_t written =
            ::write(fd, contents.data() + offset, chunk);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int error = errno;
            remove_temp();
            throw Error("could not write backup: " + path.string() + ": " +
                        std::strerror(error));
        }
        if (written == 0) {
            remove_temp();
            throw Error("could not write backup: short write: " +
                        path.string());
        }
        offset += static_cast<std::size_t>(written);
    }

    if (::fsync(fd) != 0) {
        const int error = errno;
        remove_temp();
        throw Error("could not flush backup: " + path.string() + ": " +
                    std::strerror(error));
    }

    if (::close(fd) != 0) {
        const int error = errno;
        fd = -1;
        ::unlink(temp_path.c_str());
        throw Error("could not close backup: " + path.string() + ": " +
                    std::strerror(error));
    }
    fd = -1;

    if (::rename(temp_path.c_str(), path.c_str()) != 0) {
        const int error = errno;
        ::unlink(temp_path.c_str());
        throw Error("could not replace backup: " + path.string() + ": " +
                    std::strerror(error));
    }
}

}  // namespace

bool backup_file_is_encrypted(const oyama::fs::path& path) {
    const auto input = open_backup_input(path);
    CloseFd guard{input.fd};
    char magic[8];
    ssize_t count = 0;
    do {
        count = ::read(input.fd, magic, sizeof(magic));
    } while (count < 0 && errno == EINTR);
    if (count < 0) {
        throw Error("could not read backup: " + path.string() + ": " +
                    std::strerror(errno));
    }
    return is_encrypted_backup(
        oyama::string_view(magic, static_cast<std::size_t>(count)));
}

BackupPreview preview_backup(VaultStore& vault,
                             const oyama::fs::path& path,
                             std::int64_t now_ms,
                             oyama::string_view backup_phrase) {
    const auto root = parse_backup_file(path, backup_phrase);
    const auto parsed = parse_bundle(root, now_ms);
    if (!parsed.valid) {
        BackupPreview preview;
        preview.ok = false;
        preview.errors = parsed.errors;
        preview.issues = parsed.issues;
        preview.missing = parsed.missing;
        return preview;
    }
    auto merged = merge_bundle<VaultRepositories>(vault, parsed, now_ms);
    fill_counts(merged.preview, parsed);
    return merged.preview;
}

BackupImportResult import_backup(VaultStore& vault,
                                 const oyama::fs::path& path,
                                 std::int64_t now_ms,
                                 oyama::string_view backup_phrase) {
    const auto root = parse_backup_file(path, backup_phrase);
    const auto parsed = parse_bundle(root, now_ms);
    if (!parsed.valid) {
        throw Error("backup envelope is invalid: " + parsed.errors.front());
    }
    vault.begin();
    try {
        auto merged = merge_bundle<VaultRepositories>(vault, parsed, now_ms);
        fill_counts(merged.preview, parsed);
        vault.clear();
        write_merged_state<VaultRepositories>(vault, merged);
        vault.commit();
        return BackupImportResult{merged.preview, true};
    } catch (...) {
        try {
            vault.rollback();
        } catch (...) {
            // Preserve the original failure.
        }
        throw;
    }
}

void validate_backup_size(std::size_t bytes) {
    if (bytes > kMaxBackupFileBytes) {
        throw Error("backup is too large");
    }
}

std::string export_backup_json(VaultStore& vault, std::int64_t now_ms) {
    const auto text =
        build_export(load_local<VaultRepositories>(vault), now_ms).dump();
    validate_backup_size(text.size());
    return text;
}

void export_backup(VaultStore& vault, const oyama::fs::path& path,
                   std::int64_t now_ms) {
    write_backup_file(path, export_backup_json(vault, now_ms));
}

void export_encrypted_backup(VaultStore& vault,
                             const oyama::fs::path& path,
                             std::int64_t now_ms,
                             oyama::string_view backup_phrase) {
    const auto sealed =
        encrypt_backup_json(export_backup_json(vault, now_ms), backup_phrase);
    write_backup_file(path, sealed);
}

} }  // namespace oyama::storage
