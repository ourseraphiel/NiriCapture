#include "shared/protocol.hpp"
#include "shared/thumbnail_config.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <nlohmann/json.hpp>
#include <random>
#include <sstream>
#include <utility>

namespace hyprcapture {
namespace {

using Json = nlohmann::ordered_json;

constexpr std::size_t MAX_SESSION_JSON_BYTES = 8ULL * 1024ULL * 1024ULL;
constexpr std::size_t MAX_SESSION_MONITORS = 64;
constexpr std::size_t MAX_METADATA_STRING_BYTES = 4096;
constexpr std::size_t MAX_PATH_BYTES = 4096;
constexpr int         MAX_ARTIFACT_DIMENSION = 32768;
constexpr std::int64_t MAX_SESSION_PIXELS = 192LL * 1024LL * 1024LL; // 768 MiB of RGBA, the overlay's limit
constexpr double      MAX_LOGICAL_COORDINATE = 1'000'000.0;

std::string boundedString(const std::string& value, std::size_t maxBytes) {
    if (value.size() <= maxBytes)
        return value;
    return value.substr(0, maxBytes);
}

double boundedDouble(double value, double minimum, double maximum, double fallback = 0.0) {
    if (!std::isfinite(value))
        return fallback;
    return std::clamp(value, minimum, maximum);
}

int boundedDimension(int value) {
    return value > 0 && value <= MAX_ARTIFACT_DIMENSION ? value : 0;
}

Json rectJson(const Rect& rect) {
    return Json{
        {"x", boundedDouble(rect.x, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE)},
        {"y", boundedDouble(rect.y, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE)},
        {"width", boundedDouble(rect.width, 1.0, MAX_LOGICAL_COORDINATE)},
        {"height", boundedDouble(rect.height, 1.0, MAX_LOGICAL_COORDINATE)},
    };
}

Json pointJson(const Point& point) {
    return Json{
        {"x", boundedDouble(point.x, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE)},
        {"y", boundedDouble(point.y, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE)},
    };
}

Json defaultsJson(const CaptureDefaults& defaults) {
    // The decoder rejects a session with invalid OCR settings. Truncating a
    // command or key would change its meaning, so turn OCR off instead.
    const OcrConfig ocr = validateOcrConfig(defaults.ocr).empty() ? defaults.ocr : OcrConfig{};
    return Json{
        {"ocrMode", ocr.mode},
        {"ocrEngine", ocr.engine},
        {"ocrLanguages", ocr.languages},
        {"ocrCommand", ocr.command},
        {"ocrOutput", ocr.output},
        {"ocrTimeout", ocr.timeout},
        {"ocrApiUrl", ocr.apiUrl},
        {"ocrApiKey", ocr.apiKey},
        {"mode", toString(defaults.mode)},
        {"fullscreenScope", toString(defaults.fullscreenScope)},
        {"overlayScope", toString(defaults.overlayScope)},
        {"save", defaults.save},
        {"clipboard", defaults.clipboard},
        {"showThumbnail", defaults.showThumbnail},
        {"inPlaceEditToolbar", defaults.inPlaceEditToolbar},
        {"language", boundedString(defaults.language, MAX_METADATA_STRING_BYTES)},
        {"screenshotNotification", defaults.screenshotNotification},
        {"includeCursor", defaults.includeCursor},
        {"allowQuick", defaults.allowQuick},
        {"confirmBeforeCapture", defaults.confirmBeforeCapture},
        {"selectionGuides", defaults.selectionGuides},
        {"fullscreenPreviewRounding", boundedString(defaults.fullscreenPreviewRounding, MAX_METADATA_STRING_BYTES)},
        {"saveDir", boundedString(defaults.saveDir, MAX_PATH_BYTES)},
        {"filenameTemplate", boundedString(defaults.filenameTemplate, MAX_METADATA_STRING_BYTES)},
        {"notificationTitleTemplate", boundedString(defaults.notificationTitleTemplate, MAX_METADATA_STRING_BYTES)},
        {"notificationBodyTemplate", boundedString(defaults.notificationBodyTemplate, MAX_METADATA_STRING_BYTES)},
        {"thumbnailTimeoutMs", std::clamp<std::int64_t>(defaults.thumbnailTimeoutMs, 0, 60 * 60 * 1000)},
        {"thumbnailMonitor", boundedString(defaults.thumbnailMonitor, MAX_METADATA_STRING_BYTES)},
        {"thumbnailMaxWidth", std::clamp<std::int64_t>(defaults.thumbnailMaxWidth, 48, 1024)},
        {"thumbnailMaxHeight", std::clamp<std::int64_t>(defaults.thumbnailMaxHeight, 48, 1024)},
        {"thumbnailMargin", std::clamp<std::int64_t>(defaults.thumbnailMargin, 0, 512)},
        {"thumbnailRounding", std::clamp<std::int64_t>(defaults.thumbnailRounding, 0, 128)},
        {"thumbnailOpacity", std::clamp<std::int64_t>(defaults.thumbnailOpacity, 0, 100)},
        {"thumbnailBorderSize", std::clamp<std::int64_t>(defaults.thumbnailBorderSize, 0, 16)},
        {"thumbnailPosition", validThumbnailPosition(defaults.thumbnailPosition) ? defaults.thumbnailPosition : "bottom_right"},
        {"thumbnailBorderColor", normalizedThumbnailColor(defaults.thumbnailBorderColor)},
        {"thumbnailAnimation", defaults.thumbnailAnimation},
        {"watermark", boundedString(defaults.watermark, MAX_PATH_BYTES)},
        {"watermarkPosition", toString(defaults.watermarkPosition)},
        {"watermarkWidth", boundedString(defaults.watermarkWidth, MAX_METADATA_STRING_BYTES)},
        {"watermarkOffset", boundedString(defaults.watermarkOffset, MAX_METADATA_STRING_BYTES)},
    };
}

bool stringValue(const Json& obj, const char* key, std::string& out, std::size_t maxBytes, bool required = true) {
    const auto it = obj.find(key);
    if (it == obj.end())
        return !required;
    if (!it->is_string())
        return false;
    out = it->get<std::string>();
    if (out.size() > maxBytes)
        return false;
    return true;
}

bool boolValue(const Json& obj, const char* key, bool& out, bool required = true) {
    const auto it = obj.find(key);
    if (it == obj.end())
        return !required;
    if (!it->is_boolean())
        return false;
    out = it->get<bool>();
    return true;
}

bool intValue(const Json& obj, const char* key, int& out, int minimum, int maximum, bool required = true) {
    const auto it = obj.find(key);
    if (it == obj.end())
        return !required;
    if (!it->is_number_integer())
        return false;
    const auto value = it->get<long long>();
    if (value < minimum || value > maximum)
        return false;
    out = static_cast<int>(value);
    return true;
}

bool int64Value(const Json& obj, const char* key, std::int64_t& out, std::int64_t minimum, std::int64_t maximum, bool required = true) {
    const auto it = obj.find(key);
    if (it == obj.end())
        return !required;
    if (!it->is_number_integer())
        return false;
    const auto value = it->get<std::int64_t>();
    if (value < minimum || value > maximum)
        return false;
    out = value;
    return true;
}

bool doubleValue(const Json& obj, const char* key, double& out, double minimum, double maximum, bool required = true) {
    const auto it = obj.find(key);
    if (it == obj.end())
        return !required;
    if (!it->is_number())
        return false;
    const double value = it->get<double>();
    if (!std::isfinite(value) || value < minimum || value > maximum)
        return false;
    out = value;
    return true;
}

bool rectValue(const Json& obj, const char* key, Rect& out) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_object())
        return false;
    Rect rect;
    if (!doubleValue(*it, "x", rect.x, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE) ||
        !doubleValue(*it, "y", rect.y, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE) ||
        !doubleValue(*it, "width", rect.width, 1.0, MAX_LOGICAL_COORDINATE) ||
        !doubleValue(*it, "height", rect.height, 1.0, MAX_LOGICAL_COORDINATE))
        return false;
    out = rect;
    return true;
}

bool pointValue(const Json& obj, const char* key, Point& out) {
    const auto it = obj.find(key);
    if (it == obj.end())
        return true;
    if (!it->is_object())
        return false;
    Point point;
    if (!doubleValue(*it, "x", point.x, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE) ||
        !doubleValue(*it, "y", point.y, -MAX_LOGICAL_COORDINATE, MAX_LOGICAL_COORDINATE))
        return false;
    out = point;
    return true;
}

bool parseDefaults(const Json& obj, CaptureDefaults& defaults) {
    if (!obj.is_object())
        return false;

    std::string value;
    if (stringValue(obj, "mode", value, MAX_METADATA_STRING_BYTES, false))
        defaults.mode = parseCaptureMode(value, defaults.mode);
    else
        return false;
    if (stringValue(obj, "fullscreenScope", value, MAX_METADATA_STRING_BYTES, false))
        defaults.fullscreenScope = parseFullscreenScope(value, defaults.fullscreenScope);
    else
        return false;
    if (obj.contains("overlayScope")) {
        if (!stringValue(obj, "overlayScope", value, MAX_METADATA_STRING_BYTES))
            return false;
        defaults.overlayScope = parseOverlayScope(value, defaults.overlayScope);
    }
    if (obj.contains("screenshotNotification") && !boolValue(obj, "screenshotNotification", defaults.screenshotNotification, false))
        return false;
    if (obj.contains("notificationTitleTemplate") &&
        !stringValue(obj, "notificationTitleTemplate", defaults.notificationTitleTemplate, MAX_METADATA_STRING_BYTES, false))
        return false;
    if (obj.contains("notificationBodyTemplate") &&
        !stringValue(obj, "notificationBodyTemplate", defaults.notificationBodyTemplate, MAX_METADATA_STRING_BYTES, false))
        return false;

    if (!stringValue(obj, "ocrMode", defaults.ocr.mode, 32, false) ||
        !stringValue(obj, "ocrEngine", defaults.ocr.engine, 32, false) ||
        !stringValue(obj, "ocrLanguages", defaults.ocr.languages, 4096, false) ||
        !stringValue(obj, "ocrCommand", defaults.ocr.command, 65536, false) ||
        !stringValue(obj, "ocrOutput", defaults.ocr.output, 16, false) ||
        !int64Value(obj, "ocrTimeout", defaults.ocr.timeout, 1, 86400, false) ||
        !stringValue(obj, "ocrApiUrl", defaults.ocr.apiUrl, 65536, false) ||
        !stringValue(obj, "ocrApiKey", defaults.ocr.apiKey, 65536, false) ||
        !validateOcrConfig(defaults.ocr).empty()) return false;

    return boolValue(obj, "save", defaults.save, false) && boolValue(obj, "clipboard", defaults.clipboard, false) &&
        boolValue(obj, "showThumbnail", defaults.showThumbnail, false) && boolValue(obj, "includeCursor", defaults.includeCursor, false) &&
        boolValue(obj, "inPlaceEditToolbar", defaults.inPlaceEditToolbar, false) &&
        stringValue(obj, "language", defaults.language, MAX_METADATA_STRING_BYTES, false) &&
        boolValue(obj, "allowQuick", defaults.allowQuick, false) && boolValue(obj, "confirmBeforeCapture", defaults.confirmBeforeCapture, false) &&
        boolValue(obj, "selectionGuides", defaults.selectionGuides, false) &&
        stringValue(obj, "fullscreenPreviewRounding", defaults.fullscreenPreviewRounding, MAX_METADATA_STRING_BYTES, false) &&
        stringValue(obj, "saveDir", defaults.saveDir, MAX_PATH_BYTES, false) &&
        stringValue(obj, "filenameTemplate", defaults.filenameTemplate, MAX_METADATA_STRING_BYTES, false) &&
        int64Value(obj, "thumbnailTimeoutMs", defaults.thumbnailTimeoutMs, 0, 60 * 60 * 1000, false) &&
        stringValue(obj, "thumbnailMonitor", defaults.thumbnailMonitor, MAX_METADATA_STRING_BYTES, false) &&
        int64Value(obj, "thumbnailMaxWidth", defaults.thumbnailMaxWidth, 48, 1024, false) &&
        int64Value(obj, "thumbnailMaxHeight", defaults.thumbnailMaxHeight, 48, 1024, false) &&
        int64Value(obj, "thumbnailMargin", defaults.thumbnailMargin, 0, 512, false) &&
        int64Value(obj, "thumbnailRounding", defaults.thumbnailRounding, 0, 128, false) &&
        int64Value(obj, "thumbnailOpacity", defaults.thumbnailOpacity, 0, 100, false) &&
        int64Value(obj, "thumbnailBorderSize", defaults.thumbnailBorderSize, 0, 16, false) &&
        stringValue(obj, "thumbnailPosition", defaults.thumbnailPosition, MAX_METADATA_STRING_BYTES, false) &&
        stringValue(obj, "thumbnailBorderColor", defaults.thumbnailBorderColor, kThumbnailColorMaxBytes, false) &&
        validThumbnailPosition(defaults.thumbnailPosition) && boolValue(obj, "thumbnailAnimation", defaults.thumbnailAnimation, false) &&
        stringValue(obj, "watermark", defaults.watermark, MAX_PATH_BYTES, false) &&
        stringValue(obj, "watermarkWidth", defaults.watermarkWidth, MAX_METADATA_STRING_BYTES, false) &&
        stringValue(obj, "watermarkOffset", defaults.watermarkOffset, MAX_METADATA_STRING_BYTES, false) &&
        (!obj.contains("watermarkPosition") ||
         (stringValue(obj, "watermarkPosition", value, MAX_METADATA_STRING_BYTES, false) &&
          (defaults.watermarkPosition = parseWatermarkPosition(value, defaults.watermarkPosition), true)));
}

bool monitorValue(const Json& obj, MonitorInfo& out) {
    if (!obj.is_object())
        return false;

    MonitorInfo monitor;
    if (!stringValue(obj, "name", monitor.name, MAX_METADATA_STRING_BYTES) || !rectValue(obj, "geometry", monitor.logicalGeometry) ||
        !doubleValue(obj, "scale", monitor.scale, 0.01, 100.0) || !intValue(obj, "transform", monitor.transform, 0, 7) ||
        !boolValue(obj, "focused", monitor.focused, false) ||
        !stringValue(obj, "artifactPath", monitor.artifactPath, MAX_PATH_BYTES, false) ||
        !intValue(obj, "artifactWidth", monitor.artifactWidth, 0, MAX_ARTIFACT_DIMENSION, false) ||
        !intValue(obj, "artifactHeight", monitor.artifactHeight, 0, MAX_ARTIFACT_DIMENSION, false) ||
        !boolValue(obj, "artifactTopDown", monitor.artifactTopDown, false) ||
        !stringValue(obj, "cursorArtifactPath", monitor.cursorArtifactPath, MAX_PATH_BYTES, false) ||
        !intValue(obj, "cursorArtifactWidth", monitor.cursorArtifactWidth, 0, MAX_ARTIFACT_DIMENSION, false) ||
        !intValue(obj, "cursorArtifactHeight", monitor.cursorArtifactHeight, 0, MAX_ARTIFACT_DIMENSION, false) ||
        !boolValue(obj, "cursorArtifactTopDown", monitor.cursorArtifactTopDown, false))
        return false;

    for (const auto* path : {&monitor.artifactPath, &monitor.cursorArtifactPath})
        if (!path->empty() && path->front() != '/')
            return false;
    if (!monitor.artifactPath.empty() && (monitor.artifactWidth <= 0 || monitor.artifactHeight <= 0))
        return false;
    if (!monitor.cursorArtifactPath.empty() && (monitor.cursorArtifactWidth <= 0 || monitor.cursorArtifactHeight <= 0))
        return false;
    out = std::move(monitor);
    return true;
}

} // namespace

std::string makeSessionId() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::random_device rd;
    std::mt19937_64 rng((static_cast<std::uint64_t>(now) << 1U) ^ rd());
    std::ostringstream out;
    out << std::hex << now << "-" << rng();
    return out.str();
}

std::string encodeSessionJson(const CaptureSession& session) {
    Json root;
    root["id"] = boundedString(session.id, MAX_METADATA_STRING_BYTES);
    root["defaults"] = defaultsJson(session.defaults);
    if (session.filenameMetadata) {
        root["filenameMetadata"] = Json{
            {"windowClass", boundedString(session.filenameMetadata->windowClass, MAX_METADATA_STRING_BYTES)},
            {"windowTitle", boundedString(session.filenameMetadata->windowTitle, MAX_METADATA_STRING_BYTES)},
        };
    }
    root["regionCaptureAvailable"] = session.regionCaptureAvailable;
    if (session.cursorPosition)
        root["cursorPosition"] = pointJson(*session.cursorPosition);

    root["monitors"] = Json::array();
    for (const auto& mon : session.monitors) {
        if (root["monitors"].size() >= MAX_SESSION_MONITORS)
            break;
        Json monitorJson{
            {"name", boundedString(mon.name, MAX_METADATA_STRING_BYTES)},
            {"geometry", rectJson(mon.logicalGeometry)},
            {"scale", boundedDouble(mon.scale, 0.01, 100.0, 1.0)},
            {"transform", std::clamp(mon.transform, 0, 7)},
            {"focused", mon.focused},
            {"artifactPath", boundedString(mon.artifactPath, MAX_PATH_BYTES)},
            {"artifactWidth", boundedDimension(mon.artifactWidth)},
            {"artifactHeight", boundedDimension(mon.artifactHeight)},
            {"artifactTopDown", mon.artifactTopDown},
            {"cursorArtifactPath", boundedString(mon.cursorArtifactPath, MAX_PATH_BYTES)},
            {"cursorArtifactWidth", boundedDimension(mon.cursorArtifactWidth)},
            {"cursorArtifactHeight", boundedDimension(mon.cursorArtifactHeight)},
            {"cursorArtifactTopDown", mon.cursorArtifactTopDown},
        };
        root["monitors"].push_back(std::move(monitorJson));
    }

    return root.dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::optional<CaptureSession> decodeSessionJson(const std::string& json) {
    if (json.empty() || json.size() > MAX_SESSION_JSON_BYTES || json.front() != '{')
        return std::nullopt;

    const auto root = Json::parse(json, nullptr, false);
    if (root.is_discarded() || !root.is_object())
        return std::nullopt;

    CaptureSession session;
    if (!boolValue(root, "regionCaptureAvailable", session.regionCaptureAvailable, false))
        return std::nullopt;
    if (!stringValue(root, "id", session.id, MAX_METADATA_STRING_BYTES) || session.id.empty())
        return std::nullopt;
    if (!root.contains("defaults") || !parseDefaults(root.value("defaults", Json{}), session.defaults))
        return std::nullopt;

    if (const auto metadata = root.find("filenameMetadata"); metadata != root.end()) {
        FilenameMetadata value;
        if (!metadata->is_object() ||
            !stringValue(*metadata, "windowClass", value.windowClass, MAX_METADATA_STRING_BYTES) ||
            !stringValue(*metadata, "windowTitle", value.windowTitle, MAX_METADATA_STRING_BYTES))
            return std::nullopt;
        session.filenameMetadata = std::move(value);
    }

    Point cursorPosition;
    if (!pointValue(root, "cursorPosition", cursorPosition))
        return std::nullopt;
    if (root.contains("cursorPosition"))
        session.cursorPosition = cursorPosition;

    const auto monitors = root.find("monitors");
    if (monitors == root.end() || !monitors->is_array() || monitors->size() > MAX_SESSION_MONITORS)
        return std::nullopt;

    std::int64_t pixels = 0;
    for (const auto& value : *monitors) {
        MonitorInfo monitor;
        if (!monitorValue(value, monitor))
            return std::nullopt;
        pixels += static_cast<std::int64_t>(monitor.artifactWidth) * monitor.artifactHeight +
                  static_cast<std::int64_t>(monitor.cursorArtifactWidth) * monitor.cursorArtifactHeight;
        if (pixels > MAX_SESSION_PIXELS)
            return std::nullopt;
        session.monitors.push_back(std::move(monitor));
    }

    return session;
}

} // namespace hyprcapture
