#include "shared/config.hpp"
#include "shared/thumbnail_config.hpp"
#include "shared/protocol.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>

namespace {

void require(bool condition, const char* message) {
    if (condition)
        return;

    std::cerr << "config test failed: " << message << '\n';
    std::exit(1);
}

void eraseJsonField(std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\":";
    auto begin = json.find(needle);
    require(begin != std::string::npos, "legacy json field exists");
    auto end = json.find(',', begin);
    const auto objectEnd = json.find('}', begin);
    if (end != std::string::npos && end < objectEnd) {
        json.erase(begin, end - begin + 1);
        return;
    }
    require(begin > 0 && json[begin - 1] == ',', "legacy final field has separator");
    json.erase(begin - 1, objectEnd - begin + 1);
}

void eraseDefaultsJsonField(std::string& json, const std::string& key) {
    auto parsed = nlohmann::ordered_json::parse(json);
    require(parsed.contains("defaults") && parsed["defaults"].is_object(), "legacy defaults object exists");
    require(parsed["defaults"].erase(key) == 1, "legacy defaults field exists");
    json = parsed.dump();
}

} // namespace

int main() {
    using namespace hyprcapture;

    require(parseCaptureMode("full") == CaptureMode::Fullscreen, "full mode parse");
    require(parseCaptureMode("selection") == CaptureMode::Region, "selection mode parse");
    require(parseCaptureMode("window", CaptureMode::Region) == CaptureMode::Region, "window mode falls back to region");
    require(parseCaptureMode("bad", CaptureMode::Fullscreen) == CaptureMode::Fullscreen, "mode fallback");
    require(!CaptureDefaults{}.confirmBeforeCapture, "confirm before capture default");
    require(CaptureDefaults{}.selectionGuides, "selection guides default");
    require(!CaptureDefaults{}.inPlaceEditToolbar, "in place editing defaults off");
    require(CaptureDefaults{}.language == "auto", "UI language defaults automatic");
    require(CaptureDefaults{}.screenshotNotification, "screenshot notification default");
    require(CaptureDefaults{}.fullscreenPreviewRounding == "auto", "fullscreen preview rounding default");

    require(parseFullscreenScope("all-monitors") == FullscreenScope::All, "all monitor scope parse");
    require(parseFullscreenScope("current-monitor") == FullscreenScope::Current, "current monitor scope parse");
    require(parseFullscreenScope("per_monitor") == FullscreenScope::PerMonitor, "per monitor scope parse");
    require(parseOverlayScope("fix") == OverlayScope::Fix, "fixed overlay scope parse");
    require(parseOverlayScope("forcus") == OverlayScope::Focus, "legacy misspelled focus overlay scope parse");
    require(parseOverlayScope("all-monitors") == OverlayScope::All, "all monitor overlay scope parse");

    require(parseWatermarkPosition("central") == WatermarkPosition::Central, "central watermark position parse");
    require(parseWatermarkPosition("right-meddle") == WatermarkPosition::RightMiddle, "legacy watermark position alias");
    require(parseWatermarkPosition("top_center") == WatermarkPosition::UpMiddle, "top center watermark position parse");
    require(parseWatermarkPosition("bad", WatermarkPosition::DownRight) == WatermarkPosition::DownRight, "watermark position fallback");

    require(toString(CaptureMode::Fullscreen) == "fullscreen", "fullscreen stringify");
    require(toString(FullscreenScope::PerMonitor) == "per-monitor", "per monitor stringify");
    require(toString(OverlayScope::Focus) == "focus", "focus overlay scope stringify");
    require(toString(WatermarkPosition::DownMiddle) == "down-middle", "down middle stringify");

    const auto expanded = expandUserPath("~/Pictures/Screenshots").string();
    require(expanded.find("Pictures/Screenshots") != std::string::npos, "home path expansion");
    const auto expandedPictures = expandUserPath("$XDG_PICTURES_DIR/Screenshots").string();
    require(expandedPictures.find("Screenshots") != std::string::npos, "xdg pictures path expansion");
    const auto expandedVideos = expandUserPath("$XDG_VIDEOS_DIR/Screenrecords").string();
    require(expandedVideos.find("Screenrecords") != std::string::npos, "xdg videos path expansion");
    require(makeTimestampedFilename("Screenshot-%Y.png").ends_with(".png"), "timestamp filename suffix");
    require(makeTimestampedFilename("../escape.png") == "escape.png", "filename basename clamp");
    require(makeTimestampedFilename("..") == "Screenshot.png", "invalid filename fallback");
    require(sanitizeFilenameVariable("  Firefox / Private: window?  ") == "Firefox-Private-window", "filename variable sanitization");
    require(sanitizeFilenameVariable("../../") == "unknown", "empty filename variable fallback");
    require(makeTimestampedFilename("Shot-%w-{window_class}-{window_title}.png", "org.mozilla/firefox", "Private: Window")
                .find("org.mozilla-firefox-Private-Window.png") != std::string::npos,
            "window filename template variables");
    require(formatScreenshotNotificationTemplate("Saved {filename} from {window_title} [{window_class}] in {mode}: {path}",
                                                 CaptureMode::Region,
                                                 "org.mozilla.firefox",
                                                 "Private Window",
                                                 "shot.png",
                                                 "/tmp/shot.png") ==
                "Saved shot.png from Private Window [org.mozilla.firefox] in region: /tmp/shot.png",
            "screenshot notification template variables");
    require(formatScreenshotNotificationTemplate("{window_title}/{filename}", CaptureMode::Region, {}, {}, {}, {}) == "unknown/unknown",
            "screenshot notification missing values");

    const auto regionMetadata = resolveFilenameMetadata(CaptureMode::Region);
    require(regionMetadata.windowClass == "region" && regionMetadata.windowTitle == "region", "region filename metadata");
    const auto resolvedFullscreenMetadata = resolveFilenameMetadata(CaptureMode::Fullscreen);
    require(resolvedFullscreenMetadata.windowClass == "fullscreen" && resolvedFullscreenMetadata.windowTitle == "fullscreen",
            "fullscreen filename metadata");
    require(makeTimestampedFilename("{window_class}-{window_title}.png", {}, {}) == "unknown-unknown.png",
            "missing window metadata falls back to unknown");
    require(makeTimestampedFilename("{window_class}-{window_title}.png", "selected.class", {}) == "selected.class-unknown.png",
            "missing window title falls back independently");
    require(makeTimestampedFilename("{window_class}-{window_title}.png", {}, "Selected Title") == "unknown-Selected-Title.png",
            "missing window class falls back independently");

    CaptureSession session;
    session.id = "test-session";
    session.defaults.mode = CaptureMode::Region;
    session.defaults.overlayScope = OverlayScope::All;
    session.defaults.allowQuick = true;
    session.defaults.confirmBeforeCapture = true;
    session.defaults.selectionGuides = false;
    session.defaults.inPlaceEditToolbar = true;
    session.defaults.language = "zh_CN";
    session.defaults.screenshotNotification = false;
    session.defaults.notificationTitleTemplate = "Captured {mode}";
    session.defaults.notificationBodyTemplate = "Saved {filename}";
    session.defaults.fullscreenPreviewRounding = "27";
    session.defaults.thumbnailMonitor = "DP-2";
    session.defaults.watermark = "activate-linux";
    session.defaults.watermarkPosition = WatermarkPosition::RightMiddle;
    session.defaults.watermarkWidth = "18%";
    session.defaults.watermarkOffset = "-2% 24px";
    session.cursorPosition = Point{.x = 120, .y = 240};
    session.monitors.push_back({.name = "eDP-1", .logicalGeometry = {.x = 0, .y = 0, .width = 1920, .height = 1080}, .scale = 2.0, .transform = 0, .focused = true});
    session.monitors.back().artifactPath = "/tmp/monitor.rgba";
    session.monitors.back().artifactWidth = 3840;
    session.monitors.back().artifactHeight = 2160;
    session.monitors.back().cursorArtifactPath = "/tmp/cursor.rgba";
    session.monitors.back().cursorArtifactWidth = 3840;
    session.monitors.back().cursorArtifactHeight = 2160;
    session.regionCaptureAvailable = true;
    const auto json = encodeSessionJson(session);
    require(json.find("\"overlayScope\":\"all\"") != std::string::npos, "overlay scope json");
    require(json.find("\"allowQuick\":true") != std::string::npos, "allow quick json");
    require(json.find("\"confirmBeforeCapture\":true") != std::string::npos, "confirm before capture json");
    require(json.find("\"selectionGuides\":false") != std::string::npos, "selection guides json");
    require(json.find("\"inPlaceEditToolbar\":true") != std::string::npos, "in place editing json");
    require(json.find("\"language\":\"zh_CN\"") != std::string::npos, "UI language json");
    require(json.find("\"notificationBackend\"") == std::string::npos, "notification backend absent from json");
    require(json.find("\"screenshotNotification\":false") != std::string::npos, "screenshot notification json");
    require(json.find("\"notificationTitleTemplate\":\"Captured {mode}\"") != std::string::npos, "notification title template json");
    require(json.find("\"notificationBodyTemplate\":\"Saved {filename}\"") != std::string::npos, "notification body template json");
    require(json.find("\"fullscreenPreviewRounding\":\"27\"") != std::string::npos, "fullscreen preview rounding json");
    require(json.find("\"thumbnailMonitor\":\"DP-2\"") != std::string::npos, "thumbnail monitor json");
    require(json.find("\"watermark\":\"activate-linux\"") != std::string::npos, "watermark json");
    require(json.find("\"watermarkPosition\":\"right-middle\"") != std::string::npos, "watermark position json");
    require(json.find("\"watermarkWidth\":\"18%\"") != std::string::npos, "watermark width json");
    require(json.find("\"watermarkOffset\":\"-2% 24px\"") != std::string::npos, "watermark offset json");
    require(json.find("\"cursorPosition\"") != std::string::npos, "cursor position json");
    require(json.find("\"focused\":true") != std::string::npos, "focused monitor json");
    require(json.find("\"artifactTopDown\":true") != std::string::npos, "artifact orientation json");
    require(json.find("\"cursorArtifactPath\":\"/tmp/cursor.rgba\"") != std::string::npos, "cursor artifact path json");
    require(json.find("\"cursorArtifactWidth\":3840") != std::string::npos, "cursor artifact width json");
    const auto decoded = decodeSessionJson(json);
    require(decoded.has_value(), "encoded session decodes");
    require(decoded->regionCaptureAvailable, "native region capture capability survives round trip");
    auto capabilityJson = nlohmann::json::parse(json);
    capabilityJson.erase("regionCaptureAvailable");
    const auto legacyCapability = decodeSessionJson(capabilityJson.dump());
    require(legacyCapability && !legacyCapability->regionCaptureAvailable, "older plugins do not advertise scrolling capture");
    capabilityJson["regionCaptureAvailable"] = "true";
    require(!decodeSessionJson(capabilityJson.dump()), "region capability must be a boolean");
    require(decoded->id == "test-session", "decoded id");
    require(decoded->defaults.mode == CaptureMode::Region, "decoded mode");
    require(decoded->defaults.overlayScope == OverlayScope::All, "decoded overlay scope");
    require(decoded->defaults.allowQuick, "decoded allow quick");
    require(decoded->defaults.confirmBeforeCapture, "decoded confirm before capture");
    require(!decoded->defaults.selectionGuides, "decoded selection guides");
    require(decoded->defaults.inPlaceEditToolbar, "decoded in place editing");
    require(decoded->defaults.language == "zh_CN", "decoded UI language");
    require(!decoded->defaults.screenshotNotification, "decoded screenshot notification");
    require(decoded->defaults.notificationTitleTemplate == "Captured {mode}", "decoded notification title template");
    require(decoded->defaults.notificationBodyTemplate == "Saved {filename}", "decoded notification body template");
    require(decoded->defaults.fullscreenPreviewRounding == "27", "decoded fullscreen preview rounding");
    require(decoded->defaults.thumbnailMonitor == "DP-2", "decoded thumbnail monitor");

    {
        auto styled = session;
        styled.defaults.thumbnailMaxWidth = 384;
        styled.defaults.thumbnailMaxHeight = 256;
        styled.defaults.thumbnailPosition = "top_left";
        styled.defaults.thumbnailMargin = 12;
        styled.defaults.thumbnailRounding = 19;
        styled.defaults.thumbnailOpacity = 64;
        styled.defaults.thumbnailBorderSize = 3;
        styled.defaults.thumbnailBorderColor = "#12345678";
        styled.defaults.thumbnailAnimation = false;
        const auto roundTrip = decodeSessionJson(encodeSessionJson(styled));
        require(roundTrip.has_value(), "styled thumbnail round trip");
        const auto &options = roundTrip->defaults;
        require(options.thumbnailMaxWidth == 384 && options.thumbnailMaxHeight == 256 && options.thumbnailMargin == 12 && options.thumbnailRounding == 19 &&
                    options.thumbnailOpacity == 64 && options.thumbnailBorderSize == 3 && options.thumbnailPosition == "top_left" &&
                    options.thumbnailBorderColor == "#12345678" && !options.thumbnailAnimation,
                "all thumbnail fields survive JSON");
        const auto valid = nlohmann::ordered_json::parse(encodeSessionJson(styled));
        const auto checkInteger = [&](const char *key, std::int64_t low, std::int64_t high) {
            for (const auto value : {low - 1, high + 1}) {
                auto invalid = valid;
                invalid["defaults"][key] = value;
                require(!decodeSessionJson(invalid.dump()), "thumbnail integer bounds rejected");
            }
            for (const auto value : {low, high}) {
                auto boundary = valid;
                boundary["defaults"][key] = value;
                require(decodeSessionJson(boundary.dump()).has_value(), "thumbnail integer boundary accepted");
            }
            for (const auto &value :
                 {nlohmann::ordered_json("12"), nlohmann::ordered_json(1.5), nlohmann::ordered_json(true), nlohmann::ordered_json(nullptr)}) {
                auto invalid = valid;
                invalid["defaults"][key] = value;
                require(!decodeSessionJson(invalid.dump()), "thumbnail integer type rejected");
            }
        };
        checkInteger("thumbnailMaxWidth", 48, 1024);
        checkInteger("thumbnailMaxHeight", 48, 1024);
        checkInteger("thumbnailMargin", 0, 512);
        checkInteger("thumbnailRounding", 0, 128);
        checkInteger("thumbnailOpacity", 0, 100);
        checkInteger("thumbnailBorderSize", 0, 16);
        for (const char *key : {"thumbnailPosition", "thumbnailBorderColor"}) {
            auto invalid = valid;
            invalid["defaults"][key] = 42;
            require(!decodeSessionJson(invalid.dump()), "thumbnail string type rejected");
            invalid["defaults"][key] = std::string(4097, 'x');
            require(!decodeSessionJson(invalid.dump()), "thumbnail string length rejected");
        }
        for (auto member : {&CaptureDefaults::thumbnailBorderColor}) {
            auto oversized = styled;
            oversized.defaults.*member = std::string(140000, 'x');
            const auto arguments = thumbnailStyleArguments(oversized.defaults);
            for (const auto &argument : arguments)
                require(argument.size() <= 64, "oversized thumbnail color never reaches helper argv");
            const auto sanitized = decodeSessionJson(encodeSessionJson(oversized));
            require(sanitized.has_value() && (sanitized->defaults.*member).empty(), "oversized thumbnail color cleared before JSON");
            oversized.defaults.*member = "not-a-color";
            require((normalizedThumbnailDefaults(oversized.defaults).*member).empty(), "invalid short thumbnail color cleared");
        }
        for (const char *key : {"thumbnailBorderColor"}) {
            for (const auto length : {65, 140000}) {
                auto oversized = valid;
                oversized["defaults"][key] = std::string(length, 'x');
                require(!decodeSessionJson(oversized.dump()), "protocol rejects oversized thumbnail colors");
            }
        }
        auto invalid = valid;
        invalid["defaults"]["thumbnailPosition"] = "center";
        require(!decodeSessionJson(invalid.dump()), "unknown thumbnail corner rejected");
        invalid = valid;
        invalid["defaults"]["thumbnailAnimation"] = "false";
        require(!decodeSessionJson(invalid.dump()), "thumbnail animation must be boolean");
        auto legacy = valid;
        for (const char *key :
             {"thumbnailMaxWidth", "thumbnailMaxHeight", "thumbnailPosition", "thumbnailMargin", "thumbnailRounding", "thumbnailOpacity", "thumbnailBorderSize",
              "thumbnailBorderColor", "thumbnailAnimation"})
            legacy["defaults"].erase(key);
        const auto old = decodeSessionJson(legacy.dump());
        require(old.has_value() && thumbnailStyleArguments(old->defaults) == thumbnailStyleArguments(CaptureDefaults{}),
                "missing thumbnail customization keeps original defaults");
        styled.defaults.thumbnailMaxWidth = std::numeric_limits<std::int64_t>::max();
        styled.defaults.thumbnailMaxHeight = std::numeric_limits<std::int64_t>::min();
        styled.defaults.thumbnailMargin = -1;
        styled.defaults.thumbnailRounding = 500;
        styled.defaults.thumbnailOpacity = 101;
        styled.defaults.thumbnailBorderSize = -4;
        styled.defaults.thumbnailPosition = "invalid";
        const auto clamped = decodeSessionJson(encodeSessionJson(styled));
        require(clamped.has_value() && clamped->defaults.thumbnailMaxWidth == 1024 && clamped->defaults.thumbnailMaxHeight == 48 &&
                    clamped->defaults.thumbnailMargin == 0 && clamped->defaults.thumbnailRounding == 128 && clamped->defaults.thumbnailOpacity == 100 &&
                    clamped->defaults.thumbnailBorderSize == 0 && clamped->defaults.thumbnailPosition == "bottom_right",
                "thumbnail encoder clamps untrusted numeric values");
    }

    require(decoded->cursorPosition.has_value() && decoded->cursorPosition->x == 120 && decoded->cursorPosition->y == 240, "decoded cursor position");
    require(decoded->monitors.size() == 1, "decoded object counts");
    require(decoded->monitors.front().focused, "decoded focused monitor");
    require(decoded->monitors.front().cursorArtifactPath == "/tmp/cursor.rgba", "decoded cursor artifact path");
    require(decoded->monitors.front().cursorArtifactWidth == 3840 && decoded->monitors.front().cursorArtifactHeight == 2160,
            "decoded cursor artifact dimensions");
    auto legacyEditorJson = json;
    eraseDefaultsJsonField(legacyEditorJson, "inPlaceEditToolbar");
    eraseDefaultsJsonField(legacyEditorJson, "language");
    const auto legacyEditorDecoded = decodeSessionJson(legacyEditorJson);
    require(legacyEditorDecoded.has_value(), "session without editor and language options decodes");
    require(!legacyEditorDecoded->defaults.inPlaceEditToolbar, "missing in place editing keeps disabled default");
    require(legacyEditorDecoded->defaults.language == "auto", "missing language keeps automatic default");

    auto invalidEditorJson = nlohmann::ordered_json::parse(json);
    invalidEditorJson["defaults"]["inPlaceEditToolbar"] = "true";
    require(!decodeSessionJson(invalidEditorJson.dump()), "in place editing rejects non boolean values");
    invalidEditorJson["defaults"]["inPlaceEditToolbar"] = true;
    invalidEditorJson["defaults"]["language"] = 1;
    require(!decodeSessionJson(invalidEditorJson.dump()), "UI language rejects non string values");
    invalidEditorJson["defaults"]["language"] = std::string(4097, 'x');
    require(!decodeSessionJson(invalidEditorJson.dump()), "UI language rejects oversized values");

    auto legacyOverlayJson = json;
    const auto overlayScopeField = legacyOverlayJson.find("\"overlayScope\":\"all\",");
    require(overlayScopeField != std::string::npos, "overlay scope field found for legacy test");
    legacyOverlayJson.erase(overlayScopeField, std::string("\"overlayScope\":\"all\",").size());
    const auto legacyOverlayDecoded = decodeSessionJson(legacyOverlayJson);
    require(legacyOverlayDecoded.has_value(), "session without overlay scope decodes");
    require(legacyOverlayDecoded->defaults.overlayScope == OverlayScope::Fix, "missing overlay scope keeps fixed default");

    auto legacyPreviewRoundingJson = json;
    eraseJsonField(legacyPreviewRoundingJson, "fullscreenPreviewRounding");
    const auto legacyPreviewRoundingDecoded = decodeSessionJson(legacyPreviewRoundingJson);
    require(legacyPreviewRoundingDecoded.has_value(), "session without fullscreen preview rounding decodes");
    require(legacyPreviewRoundingDecoded->defaults.fullscreenPreviewRounding == "auto",
            "missing fullscreen preview rounding keeps automatic detection");

    auto legacyScreenshotNotificationJson = json;
    eraseDefaultsJsonField(legacyScreenshotNotificationJson, "screenshotNotification");
    const auto legacyScreenshotNotificationDecoded = decodeSessionJson(legacyScreenshotNotificationJson);
    require(legacyScreenshotNotificationDecoded.has_value(), "session without screenshot notification toggle decodes");
    require(legacyScreenshotNotificationDecoded->defaults.screenshotNotification,
            "missing screenshot notification keeps enabled default");

    auto legacyNotificationTitleJson = json;
    eraseDefaultsJsonField(legacyNotificationTitleJson, "notificationTitleTemplate");
    require(decodeSessionJson(legacyNotificationTitleJson).has_value(), "session without notification title template decodes");

    auto legacyNotificationBodyJson = json;
    eraseDefaultsJsonField(legacyNotificationBodyJson, "notificationBodyTemplate");
    require(decodeSessionJson(legacyNotificationBodyJson).has_value(), "session without notification body template decodes");

    auto legacyCursorJson = json;
    eraseJsonField(legacyCursorJson, "cursorArtifactPath");
    eraseJsonField(legacyCursorJson, "cursorArtifactWidth");
    eraseJsonField(legacyCursorJson, "cursorArtifactHeight");
    eraseJsonField(legacyCursorJson, "cursorArtifactTopDown");
    const auto legacyCursorDecoded = decodeSessionJson(legacyCursorJson);
    require(legacyCursorDecoded.has_value(), "session without cursor artifact fields decodes");
    require(legacyCursorDecoded->monitors.front().cursorArtifactPath.empty(), "missing cursor artifact stays empty");

    CaptureSession invalidCursorSession = session;
    invalidCursorSession.monitors.front().cursorArtifactWidth = 0;
    require(!decodeSessionJson(encodeSessionJson(invalidCursorSession)).has_value(), "cursor artifact path requires valid dimensions");

    require(!decodeSessionJson("{not json").has_value(), "malformed json is rejected");
    require(!decodeSessionJson("{}").has_value(), "missing required protocol fields rejected");

    session.monitors.front().logicalGeometry.width = std::numeric_limits<double>::infinity();
    const auto finiteJson = encodeSessionJson(session);
    require(finiteJson.find("inf") == std::string::npos && finiteJson.find("nan") == std::string::npos, "non-finite values not serialized");

    session.monitors.front().logicalGeometry.width = 1920;
    session.monitors.front().name = std::string("bad utf8 ") + static_cast<char>(0xff);
    require(decodeSessionJson(encodeSessionJson(session)).has_value(), "invalid utf8 metadata is replaced during encoding");

    // Whatever the encoder accepts, the decoder accepts too.
    session.monitors.front().logicalGeometry.width = 0.5;
    session.monitors.front().logicalGeometry.height = 0;
    session.defaults.ocr.timeout = 0;
    session.defaults.ocr.command = std::string(70000, 'x');
    const auto clampedSession = decodeSessionJson(encodeSessionJson(session));
    require(clampedSession.has_value(), "encoded session always decodes");
    require(clampedSession->defaults.ocr.mode == "off", "invalid OCR settings are encoded as OCR off");
    session.defaults.ocr = {};

    session.monitors.front().artifactPath = "relative.rgba";
    require(!decodeSessionJson(encodeSessionJson(session)).has_value(), "relative artifact path is rejected");
    session.monitors.front().artifactPath = "/tmp/monitor.rgba";
    session.monitors.front().artifactWidth = 32768;
    session.monitors.front().artifactHeight = 32768;
    require(!decodeSessionJson(encodeSessionJson(session)).has_value(), "oversized artifact total is rejected");

    require(setenv("HOME", "/home/test", 1) == 0 && setenv("XDG_CONFIG_HOME", "/nonexistent", 1) == 0, "test environment");
    unsetenv("XDG_DATA_HOME");
    require(expandUserPath("$XDG_DATA_HOME/shots") == "/home/test/.local/share/shots", "XDG_DATA_HOME default");
    setenv("XDG_DATA_HOME", "/data", 1);
    require(expandUserPath("${XDG_DATA_HOME}/shots") == "/data/shots", "XDG_DATA_HOME value");
    setenv("XDG_DATA_HOME", "relative", 1);
    require(expandUserPath("$XDG_DATA_HOME") == "/home/test/.local/share", "relative XDG_DATA_HOME is ignored");
    require(expandUserPath("$XDG_DOWNLOAD_DIR/shots") == "/home/test/Downloads/shots", "XDG_DOWNLOAD_DIR default");
    require(expandUserPath("$XDG_NO_SUCH_DIR/shots") == "$XDG_NO_SUCH_DIR/shots", "unknown variable stays literal");

    std::cout << "hyprcapture config tests passed\n";
    return 0;
}
