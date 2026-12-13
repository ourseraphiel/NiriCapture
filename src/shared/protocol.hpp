#pragma once

#include "shared/config.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hyprcapture {

struct Rect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

struct Point {
    double x = 0.0;
    double y = 0.0;
};

struct MonitorInfo {
    std::string name;
    Rect        logicalGeometry;
    double      scale = 1.0;
    int         transform = 0;
    bool        focused = false;
    std::string artifactPath;
    int         artifactWidth = 0;
    int         artifactHeight = 0;
    bool        artifactTopDown = true;
    std::string cursorArtifactPath;
    int         cursorArtifactWidth = 0;
    int         cursorArtifactHeight = 0;
    bool        cursorArtifactTopDown = true;
};

struct CaptureSession {
    std::string              id;
    bool                     regionCaptureAvailable = false;
    CaptureDefaults          defaults;
    std::optional<Point>     cursorPosition;
    std::vector<MonitorInfo> monitors;
    std::optional<FilenameMetadata> filenameMetadata; // Resolved output metadata for a detached result.
};

std::string makeSessionId();
std::string encodeSessionJson(const CaptureSession& session);
std::optional<CaptureSession> decodeSessionJson(const std::string& json);

} // namespace hyprcapture
