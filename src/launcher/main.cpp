// NiriCapture niri launcher.
//
// Freezes the focused output with zwlr_screencopy_manager_v1, writes a
// top-down RGBA8888 artifact and a session file for the Qt UI, then starts
// niricapture-ui and waits for it. No daemon and no Hyprland dependency.

#include "shared/config.hpp"
#include "shared/protocol.hpp"
#include "shared/thumbnail_config.hpp"
#include "wlr-screencopy-client.h"

#include <nlohmann/json.hpp>
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <linux/memfd.h>
#include <memory>
#include <poll.h>
#include <spawn.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

namespace {

constexpr int           kCaptureTimeoutMs = 5000;
constexpr std::uint32_t kMaxFrameDimension = 32768; // same limit as the session protocol
constexpr std::uint32_t kShmFormatArgb8888 = 0;
constexpr std::uint32_t kShmFormatXrgb8888 = 1;

struct Options {
    std::string mode = "region";
    std::string ui;
    bool        editor = false;
    bool        keep = false;
    bool        help = false;
};

struct OutputInfo {
    wl_output*       proxy = nullptr;
    std::uint32_t    globalName = 0;
    std::uint32_t    version = 0;
    std::string      name;
};

struct Globals {
    wl_display*                          display = nullptr;
    wl_registry*                         registry = nullptr;
    wl_shm*                              shm = nullptr;
    zwlr_screencopy_manager_v1*          manager = nullptr;
    std::uint32_t                        managerVersion = 0;
    std::vector<std::unique_ptr<OutputInfo>> outputs;
};

struct FrameState {
    wl_shm*                    shm = nullptr;
    zwlr_screencopy_manager_v1* manager = nullptr;
    zwlr_screencopy_frame_v1*  frame = nullptr;
    wl_buffer*                 buffer = nullptr;
    wl_shm_pool*               pool = nullptr;
    void*                      data = MAP_FAILED;
    std::size_t                size = 0;
    int                        fd = -1;
    std::uint32_t              format = 0;
    std::uint32_t              width = 0;
    std::uint32_t              height = 0;
    std::uint32_t              stride = 0;
    bool                       haveBufferInfo = false;
    bool                       copyRequested = false;
    bool                       yInvert = false;
    bool                       ready = false;
    bool                       failed = false;
    bool                       managerV3 = false;
    std::string                error;
};

void outputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
void outputMode(void*, wl_output*, std::uint32_t, int32_t, int32_t, int32_t) {}
void outputDone(void*, wl_output*) {}
void outputScale(void*, wl_output*, int32_t) {}

void outputName(void* data, wl_output*, const char* name) {
    auto* output = static_cast<OutputInfo*>(data);
    output->name = name ? name : "";
}

void outputDescription(void*, wl_output*, const char*) {}

const wl_output_listener kOutputListener = {
    outputGeometry,
    outputMode,
    outputDone,
    outputScale,
    outputName,
    outputDescription,
};

void registryGlobal(void* data, wl_registry* registry, std::uint32_t name, const char* interface, std::uint32_t version) {
    auto* globals = static_cast<Globals*>(data);
    if (std::strcmp(interface, wl_shm_interface.name) == 0) {
        globals->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
        auto output = std::make_unique<OutputInfo>();
        output->globalName = name;
        output->version = std::min<std::uint32_t>(version, 4);
        output->proxy = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, output->version));
        if (output->proxy)
            wl_output_add_listener(output->proxy, &kOutputListener, output.get());
        globals->outputs.push_back(std::move(output));
    } else if (std::strcmp(interface, zwlr_screencopy_manager_v1_interface.name) == 0) {
        globals->managerVersion = std::min<std::uint32_t>(version, 3);
        globals->manager = static_cast<zwlr_screencopy_manager_v1*>(
            wl_registry_bind(registry, name, &zwlr_screencopy_manager_v1_interface, globals->managerVersion));
    }
}

void registryGlobalRemove(void*, wl_registry*, std::uint32_t) {}

const wl_registry_listener kRegistryListener = {
    registryGlobal,
    registryGlobalRemove,
};

bool createShmBuffer(FrameState& state) {
    if (!state.haveBufferInfo || !state.shm || !state.frame) {
        state.error = "screencopy buffer information is incomplete";
        return false;
    }
    if (state.format != kShmFormatArgb8888 && state.format != kShmFormatXrgb8888) {
        state.error = "unsupported wl_shm format " + std::to_string(state.format);
        return false;
    }
    // wl_shm sizes are int32. The width bound also keeps width * 4 from wrapping.
    if (state.width == 0 || state.height == 0 || state.width > kMaxFrameDimension || state.height > kMaxFrameDimension ||
        state.stride < state.width * 4 ||
        static_cast<std::uint64_t>(state.stride) * state.height > static_cast<std::uint64_t>(INT32_MAX)) {
        state.error = "invalid screencopy buffer geometry";
        return false;
    }

    state.size = static_cast<std::size_t>(state.stride) * state.height;
    state.fd = memfd_create("niricapture-frame", MFD_CLOEXEC);
    if (state.fd < 0) {
        state.error = std::string("memfd_create: ") + std::strerror(errno);
        return false;
    }
    if (ftruncate(state.fd, static_cast<off_t>(state.size)) != 0) {
        state.error = std::string("ftruncate: ") + std::strerror(errno);
        return false;
    }
    state.data = mmap(nullptr, state.size, PROT_READ | PROT_WRITE, MAP_SHARED, state.fd, 0);
    if (state.data == MAP_FAILED) {
        state.error = std::string("mmap: ") + std::strerror(errno);
        return false;
    }
    state.pool = wl_shm_create_pool(state.shm, state.fd, static_cast<std::int32_t>(state.size));
    if (!state.pool) {
        state.error = "wl_shm_create_pool failed";
        return false;
    }
    state.buffer = wl_shm_pool_create_buffer(state.pool, 0, static_cast<std::int32_t>(state.width),
                                             static_cast<std::int32_t>(state.height),
                                             static_cast<std::int32_t>(state.stride), state.format);
    wl_shm_pool_destroy(state.pool);
    state.pool = nullptr;
    if (!state.buffer) {
        state.error = "wl_shm_pool_create_buffer failed";
        return false;
    }
    zwlr_screencopy_frame_v1_copy(state.frame, state.buffer);
    state.copyRequested = true;
    return true;
}

void frameBuffer(void* data, zwlr_screencopy_frame_v1*, std::uint32_t format, std::uint32_t width, std::uint32_t height,
                 std::uint32_t stride) {
    auto* state = static_cast<FrameState*>(data);
    state->format = format;
    state->width = width;
    state->height = height;
    state->stride = stride;
    state->haveBufferInfo = true;
    if (!state->managerV3 && !state->copyRequested)
        createShmBuffer(*state);
}

void frameFlags(void* data, zwlr_screencopy_frame_v1*, std::uint32_t flags) {
    auto* state = static_cast<FrameState*>(data);
    state->yInvert = (flags & 1U) != 0;
}

void frameReady(void* data, zwlr_screencopy_frame_v1*, std::uint32_t, std::uint32_t, std::uint32_t) {
    static_cast<FrameState*>(data)->ready = true;
}

void frameFailed(void* data, zwlr_screencopy_frame_v1*) {
    static_cast<FrameState*>(data)->failed = true;
}

void frameDamage(void*, zwlr_screencopy_frame_v1*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) {}

void frameLinuxDmabuf(void*, zwlr_screencopy_frame_v1*, std::uint32_t, std::uint32_t, std::uint32_t) {}

void frameBufferDone(void* data, zwlr_screencopy_frame_v1*) {
    auto* state = static_cast<FrameState*>(data);
    if (!state->copyRequested)
        createShmBuffer(*state);
}

const zwlr_screencopy_frame_v1_listener kFrameListener = {
    frameBuffer,
    frameFlags,
    frameReady,
    frameFailed,
    frameDamage,
    frameLinuxDmabuf,
    frameBufferDone,
};

void releaseFrame(FrameState& state) {
    if (state.frame) {
        zwlr_screencopy_frame_v1_destroy(state.frame);
        state.frame = nullptr;
    }
    if (state.buffer) {
        wl_buffer_destroy(state.buffer);
        state.buffer = nullptr;
    }
    if (state.data != MAP_FAILED) {
        munmap(state.data, state.size);
        state.data = MAP_FAILED;
    }
    if (state.fd >= 0) {
        close(state.fd);
        state.fd = -1;
    }
}

bool captureFrame(Globals& globals, wl_output* output, FrameState& state, std::string& error) {
    state.shm = globals.shm;
    state.manager = globals.manager;
    state.managerV3 = globals.managerVersion >= 3;
    state.frame = zwlr_screencopy_manager_v1_capture_output(globals.manager, 0, output);
    if (!state.frame) {
        error = "zwlr_screencopy_manager_v1_capture_output failed";
        return false;
    }
    zwlr_screencopy_frame_v1_add_listener(state.frame, &kFrameListener, &state);

    // Cumulative deadline (audit F04): the 5 s budget bounds the whole
    // screencopy wait, not each poll, so compositor events cannot extend it.
    const auto captureDeadline = std::chrono::steady_clock::now() +
                                 std::chrono::milliseconds(kCaptureTimeoutMs);
    while (!state.ready && !state.failed && state.error.empty()) {
        if (wl_display_flush(globals.display) < 0 && errno != EAGAIN) {
            error = std::string("wl_display_flush: ") + std::strerror(errno);
            break;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            captureDeadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            error = "screencopy timed out";
            break;
        }
        pollfd descriptor {wl_display_get_fd(globals.display), POLLIN, 0};
        const int result = poll(&descriptor, 1, static_cast<int>(remaining.count()));
        if (result == 0) {
            error = "screencopy timed out";
            break;
        }
        if (result < 0) {
            if (errno == EINTR)
                continue;
            error = std::string("poll: ") + std::strerror(errno);
            break;
        }
        if (wl_display_dispatch(globals.display) < 0) {
            error = std::string("wl_display_dispatch: ") + std::strerror(errno);
            break;
        }
    }

    if (!state.error.empty())
        error = state.error;
    else if (state.failed)
        error = "compositor reported screencopy failure";
    else if (!state.ready)
        error = "screencopy did not complete";
    return error.empty();
}

std::vector<std::uint8_t> convertToRgba(const FrameState& state) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(state.width) * state.height * 4);
    const auto* source = static_cast<const std::uint8_t*>(state.data);
    for (std::uint32_t y = 0; y < state.height; ++y) {
        const auto* row = source + static_cast<std::size_t>(y) * state.stride;
        auto*       destination = rgba.data() + static_cast<std::size_t>(y) * state.width * 4;
        for (std::uint32_t x = 0; x < state.width; ++x) {
            const auto* pixel = row + static_cast<std::size_t>(x) * 4;
            destination[0] = pixel[2];
            destination[1] = pixel[1];
            destination[2] = pixel[0];
            destination[3] = state.format == kShmFormatArgb8888 ? pixel[3] : 255;
            destination += 4;
        }
    }
    return rgba;
}

bool runProcess(const std::vector<std::string>& arguments, std::string& output, int& exitCode, std::string& error) {
    int descriptors[2] {};
    if (pipe2(descriptors, O_CLOEXEC) != 0) {
        error = std::string("pipe2: ") + std::strerror(errno);
        return false;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        error = std::string("fork: ") + std::strerror(errno);
        close(descriptors[0]);
        close(descriptors[1]);
        return false;
    }
    if (pid == 0) {
        dup2(descriptors[1], STDOUT_FILENO);
        close(descriptors[0]);
        close(descriptors[1]);
        std::vector<char*> argv;
        argv.reserve(arguments.size() + 1);
        for (const auto& argument : arguments)
            argv.push_back(const_cast<char*>(argument.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(descriptors[1]);
    // `niri msg` answers with a few KiB at once. Bound both the wait and the
    // size so a stuck or broken niri cannot stall the capture or exhaust memory.
    constexpr auto        kTimeout = std::chrono::seconds(5);
    constexpr std::size_t kMaxOutput = 1024 * 1024;
    const auto            deadline = std::chrono::steady_clock::now() + kTimeout;
    std::string           failure;
    char                  buffer[4096];
    while (true) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
            failure = arguments[0] + " timed out";
            break;
        }
        pollfd    descriptor{descriptors[0], POLLIN, 0};
        const int ready = poll(&descriptor, 1, static_cast<int>(remaining));
        if (ready == 0 || (ready < 0 && errno == EINTR))
            continue;
        if (ready < 0) {
            failure = std::string("poll: ") + std::strerror(errno);
            break;
        }
        const ssize_t count = read(descriptors[0], buffer, sizeof(buffer));
        if (count == 0)
            break;
        if (count < 0) {
            if (errno == EINTR)
                continue;
            failure = std::string("read: ") + std::strerror(errno);
            break;
        }
        output.append(buffer, static_cast<std::size_t>(count));
        if (output.size() > kMaxOutput) {
            failure = arguments[0] + " produced too much output";
            break;
        }
    }
    close(descriptors[0]);
    if (!failure.empty())
        kill(pid, SIGKILL);

    int status = 0;
    while (true) {
        // A child that closed stdout may still be running: keep the deadline.
        const pid_t reaped = waitpid(pid, &status, failure.empty() ? WNOHANG : 0);
        if (reaped == pid)
            break;
        if (reaped < 0 && errno != EINTR) {
            error = std::string("waitpid: ") + std::strerror(errno);
            return false;
        }
        if (!failure.empty())
            continue;
        if (std::chrono::steady_clock::now() >= deadline) {
            failure = arguments[0] + " timed out";
            kill(pid, SIGKILL);
        } else
            poll(nullptr, 0, 10);
    }
    if (!failure.empty()) {
        error = failure;
        return false;
    }
    exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    return true;
}

struct NiriOutput {
    std::string name;
    double      x = 0.0;
    double      y = 0.0;
    double      width = 0.0;
    double      height = 0.0;
    double      scale = 1.0;
    int         transform = 0;
    std::string transformName;
};

int transformFromName(const std::string& name) {
    if (name == "Normal")
        return 0;
    if (name == "90")
        return 1;
    if (name == "180")
        return 2;
    if (name == "270")
        return 3;
    if (name == "Flipped")
        return 4;
    if (name == "Flipped90")
        return 5;
    if (name == "Flipped180")
        return 6;
    if (name == "Flipped270")
        return 7;
    return -1;
}

bool queryNiriOutput(NiriOutput& output, std::string& error) {
    std::string outputsJson;
    std::string focusedJson;
    int         outputsExit = 0;
    int         focusedExit = 0;
    if (!runProcess({"niri", "msg", "--json", "outputs"}, outputsJson, outputsExit, error))
        return false;
    if (outputsExit != 0) {
        error = "niri msg --json outputs failed with exit " + std::to_string(outputsExit);
        return false;
    }
    if (!runProcess({"niri", "msg", "--json", "focused-output"}, focusedJson, focusedExit, error))
        return false;
    if (focusedExit != 0) {
        error = "niri msg --json focused-output failed with exit " + std::to_string(focusedExit);
        return false;
    }

    const auto outputs = nlohmann::json::parse(outputsJson, nullptr, false);
    const auto focused = nlohmann::json::parse(focusedJson, nullptr, false);
    if (outputs.is_discarded() || !outputs.is_object() || focused.is_discarded() || !focused.is_object()) {
        error = "could not parse niri output JSON";
        return false;
    }
    if (!focused.contains("name") || !focused["name"].is_string() ||
        !focused.contains("logical") || !focused["logical"].is_object()) {
        error = "niri focused-output is missing name or logical geometry";
        return false;
    }

    output.name = focused["name"].get<std::string>();
    if (!outputs.contains(output.name)) {
        error = "focused output " + output.name + " is not present in niri outputs";
        return false;
    }
    const auto& logical = focused["logical"];
    if (!logical.contains("x") || !logical.contains("y") || !logical.contains("width") || !logical.contains("height") ||
        !logical.contains("scale") || !logical.contains("transform") || !logical["transform"].is_string()) {
        error = "niri logical output is missing fields";
        return false;
    }
    for (const char* key : {"x", "y", "width", "height", "scale"}) {
        if (!logical[key].is_number()) {
            error = std::string("niri logical output field ") + key + " is not a number";
            return false;
        }
    }
    output.x = logical["x"].get<double>();
    output.y = logical["y"].get<double>();
    output.width = logical["width"].get<double>();
    output.height = logical["height"].get<double>();
    output.scale = logical["scale"].get<double>();
    output.transformName = logical["transform"].get<std::string>();
    output.transform = transformFromName(output.transformName);
    if (output.transform < 0) {
        error = "unsupported niri output transform " + output.transformName;
        return false;
    }
    if (output.width <= 0.0 || output.height <= 0.0 || output.scale <= 0.0) {
        error = "niri logical output geometry is invalid";
        return false;
    }
    return true;
}

std::string environmentValue(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
}

std::string runtimeBase() {
    const std::string xdg = environmentValue("XDG_RUNTIME_DIR");
    if (xdg.empty() || xdg.front() != '/')
        return {};
    return xdg;
}

bool ensurePrivateDirectory(const std::string& path, std::string& error) {
    if (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
        error = "mkdir " + path + ": " + std::strerror(errno);
        return false;
    }
    struct stat info {};
    if (lstat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != geteuid()) {
        error = path + " is not a private directory owned by this user";
        return false;
    }
    if ((info.st_mode & 0777) != 0700 && chmod(path.c_str(), 0700) != 0) {
        error = "chmod " + path + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

bool writeExclusive(const std::string& path, const void* data, std::size_t size, std::string& error) {
    const int descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (descriptor < 0) {
        error = "open " + path + ": " + std::strerror(errno);
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t offset = 0;
    while (offset < size) {
        const ssize_t written = write(descriptor, bytes + offset, size - offset);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            error = "write " + path + ": " + std::strerror(errno);
            close(descriptor);
            return false;
        }
        if (written == 0) {
            error = "write " + path + ": no progress";
            close(descriptor);
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    if (fsync(descriptor) != 0) {
        error = "fsync " + path + ": " + std::strerror(errno);
        close(descriptor);
        return false;
    }
    if (close(descriptor) != 0) {
        error = "close " + path + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

std::string defaultUiPath() {
    char    buffer[4096];
    const ssize_t count = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (count > 0) {
        buffer[count] = '\0';
        const std::string executable(buffer);
        const auto        slash = executable.find_last_of('/');
        if (slash != std::string::npos) {
            const std::string sibling = executable.substr(0, slash + 1) + "niricapture-ui";
            if (access(sibling.c_str(), X_OK) == 0)
                return sibling;
        }
    }
    return "niricapture-ui";
}

// ---------------------------------------------------------------------------
// Launcher configuration
//
// niricapture-launch reads $XDG_CONFIG_HOME/niricapture/config.ini once per
// launch. The file is a flat INI of plugin-style keys; it is applied to the
// session defaults before the session JSON is encoded. CLI --mode/--editor
// still win. A bad config never stops a capture: every problem becomes a
// warning, which is appended to $XDG_STATE_HOME/niricapture/launcher.log and
// summarised with one desktop notification after the UI exits. The notification
// is deliberately delayed so it cannot appear in the frozen capture artifact.

constexpr std::size_t    kMaxConfigBytes = 64 * 1024;
constexpr off_t          kMaxConfigLogBytes = 256 * 1024;
constexpr std::size_t    kMaxConfigStringBytes = 4096;
constexpr std::int64_t   kMaxThumbnailTimeoutMs = 60 * 60 * 1000;

struct ConfigLoadResult {
    std::string              path;
    std::vector<std::string> warnings;
    bool                     logWritten = false;
};

std::string trimConfigValue(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n\f\v");
    if (first == std::string_view::npos)
        return {};
    const auto last = value.find_last_not_of(" \t\r\n\f\v");
    return std::string(value.substr(first, last - first + 1));
}

std::string lowerAscii(std::string_view value) {
    std::string result(value);
    for (char& ch : result)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch + ('a' - 'A'));
    return result;
}

bool parseConfigBool(std::string_view value, bool& result) {
    const std::string normalized = lowerAscii(trimConfigValue(value));
    if (normalized == "true" || normalized == "1" || normalized == "yes" || normalized == "on") {
        result = true;
        return true;
    }
    if (normalized == "false" || normalized == "0" || normalized == "no" || normalized == "off") {
        result = false;
        return true;
    }
    return false;
}

bool parseConfigInteger(std::string_view value, std::int64_t& result) {
    std::string_view input = value;
    if (!input.empty() && input.front() == '+')
        input.remove_prefix(1);
    if (input.empty())
        return false;
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size();
}

// Relative values would resolve below whatever directory the launcher was
// started in; the XDG specification says to ignore them.
std::string absoluteEnvironmentPath(const char* name) {
    const std::string value = environmentValue(name);
    return value.starts_with('/') ? value : std::string();
}

std::string homeDirectory() {
    return absoluteEnvironmentPath("HOME");
}

std::string launcherConfigPath() {
    // Test/debug override: NIRICAPTURE_CONFIG=/absolute/path/to/config.ini
    if (const std::string value = environmentValue("NIRICAPTURE_CONFIG"); !value.empty()) {
        const auto path = hyprcapture::expandUserPath(value);
        if (path.is_absolute())
            return path.string();
        std::fprintf(stderr, "niricapture-launch: NIRICAPTURE_CONFIG is not an absolute path; ignoring it\n");
    }
    const std::string configHome = absoluteEnvironmentPath("XDG_CONFIG_HOME");
    if (!configHome.empty())
        return configHome + "/niricapture/config.ini";
    const std::string home = homeDirectory();
    if (!home.empty())
        return home + "/.config/niricapture/config.ini";
    return {};
}

std::string launcherStateLogPath() {
    const std::string stateHome = absoluteEnvironmentPath("XDG_STATE_HOME");
    if (!stateHome.empty())
        return stateHome + "/niricapture/launcher.log";
    const std::string home = homeDirectory();
    if (!home.empty())
        return home + "/.local/state/niricapture/launcher.log";
    return {};
}

// The UI's expandUserPath handles ~ and $XDG_* later. The launcher additionally
// expands $HOME here so save_dir behaves as documented in the example config.
std::string expandHomeInConfigValue(std::string_view value) {
    const std::string home = homeDirectory();
    if (value == "$HOME" || value == "${HOME}")
        return home;
    if (value.starts_with("$HOME/"))
        return home.empty() ? std::string{} : home + std::string(value.substr(5));
    if (value.starts_with("${HOME}/"))
        return home.empty() ? std::string{} : home + std::string(value.substr(7));
    return std::string(value);
}

std::string normalizeWatermarkConfigId(std::string_view value) {
    std::string id = lowerAscii(trimConfigValue(value));
    if (id.starts_with("builtin:"))
        id.erase(0, 8);
    std::replace(id.begin(), id.end(), '_', '-');
    std::replace(id.begin(), id.end(), ' ', '-');
    return id;
}

bool watermarkConfigDisabled(std::string_view value) {
    const auto id = normalizeWatermarkConfigId(value);
    return id.empty() || id == "0" || id == "off" || id == "false" || id == "none" || id == "disabled";
}

bool watermarkConfigBuiltin(std::string_view value) {
    const auto id = normalizeWatermarkConfigId(value);
    const auto basename = std::filesystem::path(id).filename().string();
    return id == "hyprcam" || id == "hyprcam2" || id == "hyprcam-2" ||
           id == "unregistered-hyprcam" || id == "unregistered-hyprcam-2" || id == "unregistered-hyprcam-2.jpg" ||
           basename == "unregistered-hyprcam-2" || basename == "unregistered-hyprcam-2.jpg" ||
           id == "hypercam" || id == "hypercam2" || id == "hypercam-2" || id == "unregistered" ||
           id == "unregistered-hypercam" || id == "unregistered-hypercam-2" || id == "unregistered-hypercam-2.jpg" ||
           basename == "unregistered" || basename == "unregistered-hypercam-2" ||
           basename == "unregistered-hypercam-2.jpg" ||
           id == "activate-linux" || id == "activatelinux" || id == "linux-activation";
}

std::string configTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local {};
    localtime_r(&time, &local);
    char buffer[40] {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S%z", &local);
    return buffer;
}

bool appendConfigLog(const std::string& path, const std::vector<std::string>& warnings) {
    if (path.empty())
        return false;
    std::error_code error;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, error);
        if (!error)
            std::filesystem::permissions(parent, std::filesystem::perms::owner_all,
                                         std::filesystem::perm_options::replace, error);
    }
    if (error)
        return false;
    const int descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0)
        return false;
    fchmod(descriptor, 0600);
    // A config that warns on every launch must not grow the log forever.
    struct stat info {};
    if (fstat(descriptor, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > kMaxConfigLogBytes &&
        ftruncate(descriptor, 0) != 0) {
        close(descriptor);
        return false;
    }
    const std::string stamp = configTimestamp();
    bool success = true;
    for (const auto& warning : warnings) {
        const std::string entry = "[" + stamp + "] niricapture-launch: " + warning + "\n";
        std::size_t offset = 0;
        while (offset < entry.size()) {
            const ssize_t written = write(descriptor, entry.data() + offset, entry.size() - offset);
            if (written < 0) {
                if (errno == EINTR)
                    continue;
                success = false;
                break;
            }
            if (written == 0) {
                success = false;
                break;
            }
            offset += static_cast<std::size_t>(written);
        }
        if (!success)
            break;
    }
    close(descriptor);
    return success;
}

bool waitForNotificationProcess(pid_t pid, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    int  status = 0;
    bool killed = false;
    for (;;) {
        const pid_t result = waitpid(pid, &status, killed ? 0 : WNOHANG);
        if (result == pid)
            return !killed && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (result < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            // Nothing to clean up in notify-send, and it may ignore SIGTERM.
            kill(pid, SIGKILL);
            killed = true;
            continue;
        }
        usleep(10 * 1000);
    }
}

void sendNotification(const char* urgency, const std::string& title, std::string body) {
    if (body.size() > 512)
        body = body.substr(0, 512) + "...";

    std::vector<std::string> arguments {
        "notify-send",
        "--app-name=NiriCapture",
        std::string("--urgency=") + urgency,
        "--expire-time=6000",
        "--",
        title,
        body,
    };
    std::vector<char*> pointers;
    pointers.reserve(arguments.size() + 1);
    for (auto& argument : arguments)
        pointers.push_back(argument.data());
    pointers.push_back(nullptr);

    pid_t child = -1;
    const int spawnResult = posix_spawnp(&child, "notify-send", nullptr, nullptr, pointers.data(), environ);
    if (spawnResult != 0) {
        std::fprintf(stderr, "niricapture-launch: could not start notify-send: %s\n", std::strerror(spawnResult));
        return;
    }
    if (!waitForNotificationProcess(child, 5000))
        std::fprintf(stderr, "niricapture-launch: notify-send failed or timed out\n");
}

bool g_failureNotified = false;

// Reports a fatal error and returns the exit code. A keybind launch has no
// terminal, so there the message must also reach the desktop. Call this after
// cleaning up: notify-send may take a while.
int fail(const std::string& message, int exitCode = 1) {
    std::fprintf(stderr, "niricapture-launch: %s\n", message.c_str());
    if (!isatty(STDERR_FILENO)) {
        g_failureNotified = true;
        sendNotification("normal", "NiriCapture failed", message);
    }
    return exitCode;
}

void notifyConfigWarnings(const ConfigLoadResult& result) {
    // One notification per launch; the warnings are in the log either way.
    if (result.warnings.empty() || g_failureNotified)
        return;
    const std::string logPath = launcherStateLogPath();
    std::string body;
    if (result.logWritten && !logPath.empty())
        body = std::to_string(result.warnings.size()) + " warning(s) in " + result.path + "; see " + logPath;
    else
        body = std::to_string(result.warnings.size()) + " warning(s) in " + result.path + "; " + result.warnings.front();
    sendNotification("normal", "NiriCapture config warning", std::move(body));
}

class ConfigWarningNotifier {
public:
    explicit ConfigWarningNotifier(ConfigLoadResult result) : m_result(std::move(result)) {}
    ~ConfigWarningNotifier() { notifyConfigWarnings(m_result); }
    ConfigWarningNotifier(const ConfigWarningNotifier&) = delete;
    ConfigWarningNotifier& operator=(const ConfigWarningNotifier&) = delete;

private:
    ConfigLoadResult m_result;
};

ConfigLoadResult loadLauncherConfig(hyprcapture::CaptureDefaults& defaults) {
    ConfigLoadResult result;
    result.path = launcherConfigPath();
    if (result.path.empty())
        return result;

    const auto finish = [&]() {
        if (!result.warnings.empty()) {
            result.logWritten = appendConfigLog(launcherStateLogPath(), result.warnings);
            for (const auto& warning : result.warnings)
                std::fprintf(stderr, "niricapture-launch: %s\n", warning.c_str());
            if (!result.logWritten)
                std::fprintf(stderr, "niricapture-launch: could not write config log to %s\n", launcherStateLogPath().c_str());
        }
        return std::move(result);
    };

    // Check and read the same open file, so replacing it cannot bypass the limit.
    const int descriptor = open(result.path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (descriptor < 0) {
        if (errno != ENOENT)
            result.warnings.push_back(result.path + ": " + std::strerror(errno) + "; using built-in defaults");
        return finish();
    }
    struct stat info {};
    if (fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode)) {
        close(descriptor);
        result.warnings.push_back(result.path + ": not a regular file; using built-in defaults");
        return finish();
    }
    std::string content(kMaxConfigBytes + 1, '\0');
    std::size_t contentSize = 0;
    ssize_t     count = 0;
    while (contentSize < content.size()) {
        count = read(descriptor, content.data() + contentSize, content.size() - contentSize);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        contentSize += static_cast<std::size_t>(count);
    }
    const int readError = count < 0 ? errno : 0;
    close(descriptor);
    if (readError != 0) {
        result.warnings.push_back(result.path + ": " + std::strerror(readError) + "; using built-in defaults");
        return finish();
    }
    if (contentSize > kMaxConfigBytes) {
        result.warnings.push_back(result.path + ": file is larger than 64 KiB; using built-in defaults");
        return finish();
    }
    content.resize(contentSize);
    std::istringstream file(content);

    std::string line;
    int         lineNumber = 0;
    bool        firstLine = true;
    while (std::getline(file, line)) {
        ++lineNumber;
        if (firstLine) {
            firstLine = false;
            if (line.starts_with("\xEF\xBB\xBF"))
                line.erase(0, 3);
        }
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.find('\0') != std::string::npos) {
            result.warnings.push_back(result.path + ":" + std::to_string(lineNumber) +
                                      ": line contains NUL; line ignored");
            continue;
        }
        const std::string trimmed = trimConfigValue(line);
        if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';')
            continue;
        if (trimmed.front() == '[') {
            result.warnings.push_back(result.path + ":" + std::to_string(lineNumber) +
                                      ": sections are not supported; line ignored");
            continue;
        }
        const auto equals = trimmed.find('=');
        if (equals == std::string::npos) {
            result.warnings.push_back(result.path + ":" + std::to_string(lineNumber) +
                                      ": malformed line (missing '='); line ignored");
            continue;
        }

        std::string key = lowerAscii(trimConfigValue(std::string_view(trimmed).substr(0, equals)));
        std::string value = trimConfigValue(std::string_view(trimmed).substr(equals + 1));
        if (key.empty()) {
            result.warnings.push_back(result.path + ":" + std::to_string(lineNumber) + ": empty key; line ignored");
            continue;
        }
        if (value.find('\0') != std::string::npos) {
            result.warnings.push_back(result.path + ":" + std::to_string(lineNumber) + ": value contains NUL; line ignored");
            continue;
        }
        if (value.size() >= 2) {
            const char front = value.front();
            const char back = value.back();
            if ((front == '"' && back == '"') || (front == '\'' && back == '\''))
                value = value.substr(1, value.size() - 2);
        }

        const auto warn = [&](const std::string& message) {
            result.warnings.push_back(result.path + ":" + std::to_string(lineNumber) + ": " + message);
        };
        const auto assignString = [&](std::string& target, const std::string& next, std::string_view name, bool rejectEmpty) {
            if (next.size() > kMaxConfigStringBytes) {
                warn(std::string(name) + " is longer than 4096 bytes; keeping previous value");
                return false;
            }
            if (rejectEmpty && next.empty()) {
                warn(std::string(name) + " is empty; keeping previous value");
                return false;
            }
            target = next;
            return true;
        };
        const auto assignBool = [&](bool& target, const std::string& next, std::string_view name) {
            bool parsed = false;
            if (!parseConfigBool(next, parsed)) {
                warn(std::string(name) + " must be true or false; keeping previous value");
                return;
            }
            target = parsed;
        };
        const auto assignInt = [&](std::int64_t& target, const std::string& next, std::string_view name,
                                   std::int64_t minimum, std::int64_t maximum) {
            std::int64_t parsed = 0;
            if (!parseConfigInteger(next, parsed)) {
                warn(std::string(name) + " must be an integer; keeping previous value");
                return;
            }
            if (parsed < minimum || parsed > maximum) {
                const auto clamped = std::clamp(parsed, minimum, maximum);
                warn(std::string(name) + " is out of range " + std::to_string(minimum) + ".." + std::to_string(maximum) +
                     "; clamped to " + std::to_string(clamped));
                parsed = clamped;
            }
            target = parsed;
        };

        if (key == "save") {
            assignBool(defaults.save, value, key);
        } else if (key == "clipboard") {
            assignBool(defaults.clipboard, value, key);
        } else if (key == "show_thumbnail") {
            assignBool(defaults.showThumbnail, value, key);
        } else if (key == "screenshot_notification") {
            assignBool(defaults.screenshotNotification, value, key);
        } else if (key == "confirm_before_capture") {
            assignBool(defaults.confirmBeforeCapture, value, key);
        } else if (key == "selection_guides") {
            assignBool(defaults.selectionGuides, value, key);
        } else if (key == "save_dir") {
            const std::string previous = defaults.saveDir;
            if (assignString(defaults.saveDir, value, key, true)) {
                const std::string expanded = expandHomeInConfigValue(defaults.saveDir);
                if (expanded.empty()) {
                    warn("save_dir cannot be expanded because HOME is unset; keeping previous value");
                    defaults.saveDir = previous;
                } else if (expanded.size() > kMaxConfigStringBytes) {
                    warn("save_dir is longer than 4096 bytes after expansion; keeping previous value");
                    defaults.saveDir = previous;
                } else if (const auto path = hyprcapture::expandUserPath(expanded).string();
                           path.starts_with('$') || path.starts_with('~')) {
                    warn("save_dir cannot be expanded; keeping previous value");
                    defaults.saveDir = previous;
                } else {
                    defaults.saveDir = expanded;
                }
            }
        } else if (key == "filename_template") {
            assignString(defaults.filenameTemplate, value, key, false);
        } else if (key == "language") {
            assignString(defaults.language, value, key, false);
        } else if (key == "notification_title_template") {
            assignString(defaults.notificationTitleTemplate, value, key, false);
        } else if (key == "notification_body_template") {
            assignString(defaults.notificationBodyTemplate, value, key, false);
        } else if (key == "thumbnail_timeout_ms") {
            assignInt(defaults.thumbnailTimeoutMs, value, key, 0, kMaxThumbnailTimeoutMs);
        } else if (key == "thumbnail_monitor") {
            assignString(defaults.thumbnailMonitor, value, key, false);
        } else if (key == "thumbnail_max_width") {
            assignInt(defaults.thumbnailMaxWidth, value, key, 48, 1024);
        } else if (key == "thumbnail_max_height") {
            assignInt(defaults.thumbnailMaxHeight, value, key, 48, 1024);
        } else if (key == "thumbnail_margin") {
            assignInt(defaults.thumbnailMargin, value, key, 0, 512);
        } else if (key == "thumbnail_rounding") {
            assignInt(defaults.thumbnailRounding, value, key, 0, 128);
        } else if (key == "thumbnail_opacity") {
            assignInt(defaults.thumbnailOpacity, value, key, 0, 100);
        } else if (key == "thumbnail_border_size") {
            assignInt(defaults.thumbnailBorderSize, value, key, 0, 16);
        } else if (key == "thumbnail_position") {
            const std::string normalized = lowerAscii(value);
            if (hyprcapture::validThumbnailPosition(normalized))
                defaults.thumbnailPosition = normalized;
            else
                warn("thumbnail_position must be top_left, top_right, bottom_left or bottom_right; keeping previous value");
        } else if (key == "thumbnail_border_color") {
            if (value.size() > hyprcapture::kThumbnailColorMaxBytes) {
                warn("thumbnail_border_color is longer than 64 bytes; keeping previous value");
            } else {
                if (!value.empty() && hyprcapture::normalizedThumbnailColor(value).empty())
                    warn("thumbnail_border_color is invalid; the palette color will be used");
                defaults.thumbnailBorderColor = value;
            }
        } else if (key == "thumbnail_animation") {
            assignBool(defaults.thumbnailAnimation, value, key);
        } else if (key == "watermark") {
            if (assignString(defaults.watermark, value, key, false) && !defaults.watermark.empty() &&
                !watermarkConfigDisabled(defaults.watermark) && !watermarkConfigBuiltin(defaults.watermark)) {
                const auto watermarkPath = hyprcapture::expandUserPath(defaults.watermark);
                std::error_code existsError;
                const bool exists = std::filesystem::exists(watermarkPath, existsError);
                if (existsError) {
                    warn("cannot access watermark file '" + defaults.watermark + "': " + existsError.message());
                } else if (!exists) {
                    warn("watermark file '" + defaults.watermark + "' does not exist; no watermark will be drawn");
                } else if (lowerAscii(watermarkPath.extension().string()) == ".svg") {
                    warn("external SVG watermark files are ignored; no watermark will be drawn");
                }
            }
        } else if (key == "watermark_position") {
            const auto first = hyprcapture::parseWatermarkPosition(value, hyprcapture::WatermarkPosition::UpLeft);
            const auto second = hyprcapture::parseWatermarkPosition(value, hyprcapture::WatermarkPosition::DownRight);
            if (first != second)
                warn("watermark_position is invalid; keeping previous value");
            else
                defaults.watermarkPosition = first;
        } else if (key == "watermark_width") {
            assignString(defaults.watermarkWidth, value, key, false);
        } else if (key == "watermark_offset") {
            assignString(defaults.watermarkOffset, value, key, false);
        } else if (key == "ocr_mode" || key == "ocr_engine" || key == "ocr_languages" ||
                   key == "ocr_command" || key == "ocr_output" || key == "ocr_timeout" ||
                   key == "ocr_api_url" || key == "ocr_api_key") {
            std::string ocrError;
            if (!hyprcapture::setOcrConfigValue(defaults.ocr, key, value, ocrError))
                warn(std::string(key) + ": " + ocrError + "; keeping previous value");
        } else if (key == "include_cursor") {
            warn("include_cursor is not supported on niri; keeping it off");
        } else if (key == "notification_backend") {
            warn("notification_backend is fixed to system on niri; ignoring");
        } else if (key == "screenshot_mode" || key == "show_hdr_control" || key == "screenshot_format" ||
                   key.starts_with("hdr_")) {
            warn(std::string(key) + " is not supported on niri; ignoring");
        } else if (key == "window_background" || key == "window_border" || key == "window_shadow" ||
                   key == "fushion_mode" || key == "fusion_mode" || key == "capture_fullscreen_clients_as_monitor" ||
                   key == "dynamic_window_metadata" || key == "window_wheel_scroll" || key == "window_wheel_scope") {
            warn(std::string(key) + " is not supported on niri; ignoring");
        } else if (key.starts_with("record_")) {
            warn(std::string(key) + " is not supported on niri; ignoring");
        } else {
            warn("unknown key '" + key + "'; ignoring");
        }
    }

    defaults = hyprcapture::normalizedThumbnailDefaults(std::move(defaults));
    return finish();
}

bool parseOptions(int argc, char** argv, Options& options, std::string& error) {
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "-h" || argument == "--help") {
            options.help = true;
        } else if (argument == "--keep") {
            options.keep = true;
        } else if (argument == "--editor") {
            options.editor = true;
        } else if (argument == "--mode" || argument == "--ui") {
            if (index + 1 >= argc) {
                error = argument + " requires a value";
                return false;
            }
            const std::string value = argv[++index];
            if (argument == "--mode")
                options.mode = value;
            else
                options.ui = value;
        } else {
            error = "unknown argument " + argument;
            return false;
        }
    }
    return true;
}

void printUsage(const char* program) {
    std::printf("Usage: %s [options]\n\n", program);
    std::printf("Options:\n");
    std::printf("  --mode <fullscreen|region>  Capture mode for the UI session (default: region)\n");
    std::printf("  --editor                    Open the annotation editor after selecting the capture\n");
    std::printf("  --ui <path>                 UI executable (default: sibling niricapture-ui)\n");
    std::printf("  --keep                      Keep the runtime session files after the UI exits\n");
    std::printf("  -h, --help                  Show this help\n");
}

// The per-user root above `directory` stays: another launcher may be about to
// create its own session directory in it.
void cleanupSession(const std::string& directory, const std::vector<std::string>& files) {
    for (const auto& file : files)
        unlink(file.c_str());
    rmdir(directory.c_str());
}

// Held from before the capture until the UI is gone, so that a second launch
// neither photographs the first overlay nor stacks another one on top of it.
// The kernel drops the lock with the process, however it dies.
class CaptureLock {
public:
    explicit CaptureLock(const std::string& root) {
        m_descriptor = open((root + "/launcher.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (m_descriptor >= 0 && flock(m_descriptor, LOCK_EX | LOCK_NB) == 0)
            return;
        m_busy = m_descriptor >= 0 && errno == EWOULDBLOCK;
        if (!m_busy)
            std::fprintf(stderr, "niricapture-launch: warning: could not lock %s: %s\n", root.c_str(), std::strerror(errno));
    }
    ~CaptureLock() {
        if (m_descriptor >= 0)
            close(m_descriptor);
    }
    CaptureLock(const CaptureLock&) = delete;
    CaptureLock& operator=(const CaptureLock&) = delete;
    bool busy() const { return m_busy; }

private:
    int  m_descriptor = -1;
    bool m_busy = false;
};

// Signal forwarding for the UI wait (audit F03). The handler only writes the
// signal number to a self-pipe (async-signal-safe); all kill/wait logic runs
// in waitForUiProcess() in the main flow.
int g_uiSignalPipeWrite = -1;

void forwardUiSignal(int signo) {
    if (g_uiSignalPipeWrite >= 0) {
        const unsigned char byte = static_cast<unsigned char>(signo);
        const ssize_t ignored = write(g_uiSignalPipeWrite, &byte, 1);
        (void) ignored;
    }
}

bool installUiSignalHandlers(int pipeFds[2]) {
    pipeFds[0] = pipeFds[1] = -1;
    if (pipe2(pipeFds, O_CLOEXEC | O_NONBLOCK) != 0)
        return false;
    g_uiSignalPipeWrite = pipeFds[1];
    struct sigaction action {};
    action.sa_handler = forwardUiSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    for (const int signo : {SIGTERM, SIGINT, SIGHUP})
        sigaction(signo, &action, nullptr);
    return true;
}

enum class UiWaitOutcome { Exited, Signaled, TimedOut, Unresponsive, Error };

struct UiWaitTimeouts {
    std::chrono::milliseconds total;  // for a UI that sends no heartbeat
    std::chrono::milliseconds silence; // since the last heartbeat
};

// Waits for the UI child, forwarding SIGTERM/SIGINT/SIGHUP received by the
// launcher to the child. niricapture-ui writes a heartbeat from its event loop
// and may stay open for as long as that continues: stopping it would discard
// the annotations. A UI without heartbeats is bounded in total. After a
// forwarded signal or a timeout the child gets a 5 s grace period, then SIGKILL.
UiWaitOutcome waitForUiProcess(pid_t child, int signalPipeRead, int heartbeatRead, const UiWaitTimeouts& timeouts,
                               int& status, int& receivedSignal) {
    using namespace std::chrono;
    auto deadline = steady_clock::now() + timeouts.total;
    bool heartbeatSeen = false;
    constexpr auto kGrace = milliseconds(5000);
    enum class Phase { Waiting, Forwarded, Killed };
    Phase phase = Phase::Waiting;
    auto graceDeadline = steady_clock::now();
    bool timedOut = false;
    status = 0;
    receivedSignal = 0;
    for (;;) {
        int childStatus = 0;
        const pid_t waited = waitpid(child, &childStatus, WNOHANG);
        if (waited == child) {
            status = childStatus;
            if (phase == Phase::Waiting)
                return UiWaitOutcome::Exited;
            if (timedOut)
                return heartbeatSeen ? UiWaitOutcome::Unresponsive : UiWaitOutcome::TimedOut;
            return UiWaitOutcome::Signaled;
        }
        if (waited < 0 && errno != EINTR)
            return UiWaitOutcome::Error;

        if (phase == Phase::Waiting) {
            char beats[64];
            while (heartbeatRead >= 0 && read(heartbeatRead, beats, sizeof(beats)) > 0) {
                heartbeatSeen = true;
                deadline = steady_clock::now() + timeouts.silence;
            }
            if (signalPipeRead >= 0) {
                pollfd descriptor {signalPipeRead, POLLIN, 0};
                if (poll(&descriptor, 1, 0) > 0 && (descriptor.revents & POLLIN) != 0) {
                    unsigned char byte = 0;
                    if (read(signalPipeRead, &byte, 1) == 1 && byte != 0)
                        receivedSignal = byte;
                }
            }
            if (receivedSignal != 0) {
                kill(child, receivedSignal);
                phase = Phase::Forwarded;
                graceDeadline = steady_clock::now() + kGrace;
            } else if (steady_clock::now() >= deadline) {
                timedOut = true;
                receivedSignal = SIGTERM;
                kill(child, SIGTERM);
                phase = Phase::Forwarded;
                graceDeadline = steady_clock::now() + kGrace;
            }
        } else if (phase == Phase::Forwarded && steady_clock::now() >= graceDeadline) {
            kill(child, SIGKILL);
            phase = Phase::Killed;
        }

        if (signalPipeRead >= 0) {
            pollfd descriptor {signalPipeRead, POLLIN, 0};
            poll(&descriptor, 1, 100);
        } else {
            poll(nullptr, 0, 100);
        }
    }
}

UiWaitTimeouts uiWaitTimeoutsFromEnv() {
    // The silence bound must exceed anything that blocks the UI thread, such
    // as clipboard helpers; the total bound must leave time for interaction.
    constexpr UiWaitTimeouts kDefaults {std::chrono::minutes(10), std::chrono::minutes(1)};
    const char* value = std::getenv("NIRICAPTURE_UI_WAIT_TIMEOUT_MS");
    if (!value || !*value)
        return kDefaults;
    long long parsed = 0;
    const auto* const end = value + std::strlen(value);
    const auto result = std::from_chars(value, end, parsed);
    if (result.ec != std::errc{} || result.ptr != end || parsed <= 0) {
        std::fprintf(stderr, "niricapture-launch: NIRICAPTURE_UI_WAIT_TIMEOUT_MS=%s is not a positive integer; ignoring it\n", value);
        return kDefaults;
    }
    return {std::chrono::milliseconds(parsed), std::chrono::milliseconds(parsed)};
}

} // namespace

int main(int argc, char** argv) {
    Options     options;
    std::string error;
    if (!parseOptions(argc, argv, options, error)) {
        return fail(error, 2);
    }
    if (options.help) {
        printUsage(argv[0]);
        return 0;
    }

    hyprcapture::CaptureDefaults configDefaults;
    ConfigWarningNotifier      configNotifier(loadLauncherConfig(configDefaults));

    hyprcapture::CaptureMode mode = hyprcapture::CaptureMode::Region;
    if (options.mode == "fullscreen") {
        mode = hyprcapture::CaptureMode::Fullscreen;
    } else if (options.mode == "region") {
        mode = hyprcapture::CaptureMode::Region;
    } else {
        return fail("invalid mode " + options.mode + " (expected fullscreen or region)", 2);
    }

    const std::string base = runtimeBase();
    if (base.empty())
        return fail("XDG_RUNTIME_DIR is not set to an absolute path");
    const std::string root = base + "/niricapture-" + std::to_string(geteuid());
    if (!ensurePrivateDirectory(root, error))
        return fail(error);
    const CaptureLock lock(root);
    if (lock.busy()) {
        // The open overlay is feedback enough; a notification would only cover it.
        std::fprintf(stderr, "niricapture-launch: another capture is already open\n");
        return 1;
    }

    NiriOutput niri;
    if (!queryNiriOutput(niri, error))
        return fail(error);
    std::fprintf(stderr, "niricapture-launch: focused output %s %.0fx%.0f scale %.3f transform %s\n", niri.name.c_str(),
                 niri.width, niri.height, niri.scale, niri.transformName.c_str());

    Globals globals;
    globals.display = wl_display_connect(nullptr);
    if (!globals.display) {
        return fail("cannot connect to the Wayland display");
    }
    globals.registry = wl_display_get_registry(globals.display);
    wl_registry_add_listener(globals.registry, &kRegistryListener, &globals);
    if (wl_display_roundtrip(globals.display) < 0 || wl_display_roundtrip(globals.display) < 0) {
        wl_display_disconnect(globals.display);
        return fail("Wayland registry roundtrip failed");
    }
    if (!globals.shm || !globals.manager) {
        wl_display_disconnect(globals.display);
        return fail("required Wayland globals are missing (wl_shm or zwlr_screencopy_manager_v1)");
    }

    OutputInfo* target = nullptr;
    for (const auto& output : globals.outputs) {
        if (output->name == niri.name) {
            target = output.get();
            break;
        }
    }
    if (!target || !target->proxy) {
        wl_display_disconnect(globals.display);
        return fail("no Wayland output matches niri output " + niri.name);
    }

    FrameState frame;
    const bool captured = captureFrame(globals, target->proxy, frame, error);
    if (!captured) {
        releaseFrame(frame);
        wl_display_disconnect(globals.display);
        return fail(error);
    }
    const bool topDown = !frame.yInvert;
    std::vector<std::uint8_t> rgba = convertToRgba(frame);
    std::fprintf(stderr, "niricapture-launch: captured %ux%u stride %u format %s top-down %d\n", frame.width, frame.height,
                 frame.stride, frame.format == kShmFormatArgb8888 ? "ARGB8888" : "XRGB8888", topDown ? 1 : 0);
    const std::uint32_t artifactWidth = frame.width;
    const std::uint32_t artifactHeight = frame.height;
    releaseFrame(frame);
    wl_display_disconnect(globals.display);

    std::string templatePath = root + "/capture-XXXXXX";
    std::vector<char> templateBuffer(templatePath.begin(), templatePath.end());
    templateBuffer.push_back('\0');
    char* created = mkdtemp(templateBuffer.data());
    if (!created) {
        return fail("mkdtemp " + root + ": " + std::strerror(errno));
    }
    const std::string directory(created);
    const std::string artifactPath = directory + "/frame.rgba";
    const std::string sessionPath = directory + "/session.json";

    if (!writeExclusive(artifactPath, rgba.data(), rgba.size(), error)) {
        cleanupSession(directory, {artifactPath, sessionPath});
        return fail(error);
    }
    struct stat artifactInfo {};
    if (stat(artifactPath.c_str(), &artifactInfo) != 0 || static_cast<std::uint64_t>(artifactInfo.st_size) != rgba.size()) {
        cleanupSession(directory, {artifactPath, sessionPath});
        return fail("artifact size check failed");
    }

    hyprcapture::CaptureSession session;
    session.defaults = std::move(configDefaults);
    session.id = hyprcapture::makeSessionId();
    session.regionCaptureAvailable = true;
    session.defaults.mode = mode;
    session.defaults.inPlaceEditToolbar = options.editor;
    session.defaults.includeCursor = false;

    hyprcapture::MonitorInfo monitor;
    monitor.name = niri.name;
    monitor.logicalGeometry = {niri.x, niri.y, niri.width, niri.height};
    monitor.scale = niri.scale;
    monitor.transform = niri.transform;
    monitor.focused = true;
    monitor.artifactPath = artifactPath;
    monitor.artifactWidth = static_cast<int>(artifactWidth);
    monitor.artifactHeight = static_cast<int>(artifactHeight);
    monitor.artifactTopDown = topDown;
    session.monitors.push_back(monitor);

    const std::string sessionJson = hyprcapture::encodeSessionJson(session);
    const auto        decoded = hyprcapture::decodeSessionJson(sessionJson);
    if (!decoded || decoded->monitors.size() != 1 || decoded->monitors.front().artifactPath != artifactPath ||
        decoded->monitors.front().artifactWidth != static_cast<int>(artifactWidth) ||
        decoded->monitors.front().artifactHeight != static_cast<int>(artifactHeight)) {
        cleanupSession(directory, {artifactPath, sessionPath});
        return fail("generated session JSON failed protocol validation");
    }
    if (!writeExclusive(sessionPath, sessionJson.data(), sessionJson.size(), error)) {
        cleanupSession(directory, {artifactPath, sessionPath});
        return fail(error);
    }

    std::fprintf(stderr, "niricapture-launch: artifact %s (%llu bytes, expected %llu)\n", artifactPath.c_str(),
                 static_cast<unsigned long long>(rgba.size()),
                 static_cast<unsigned long long>(static_cast<std::uint64_t>(artifactWidth) * artifactHeight * 4));
    std::fprintf(stderr, "niricapture-launch: session %s\n", sessionPath.c_str());

    const std::string uiPath = options.ui.empty() ? defaultUiPath() : options.ui;
    std::vector<std::string> arguments {
        uiPath,
        "--session-json-file",
        sessionPath,
        "--mode",
        hyprcapture::toString(mode),
    };
    std::vector<char*> argumentPointers;
    argumentPointers.reserve(arguments.size() + 1);
    for (auto& argument : arguments)
        argumentPointers.push_back(argument.data());
    argumentPointers.push_back(nullptr);

    std::fprintf(stderr, "niricapture-launch: starting %s\n", uiPath.c_str());
    int signalPipeFds[2] {-1, -1};
    if (!installUiSignalHandlers(signalPipeFds))
        std::fprintf(stderr, "niricapture-launch: warning: could not install signal handlers; forwarding unavailable\n");
    int heartbeatFds[2] {-1, -1};
    if (pipe2(heartbeatFds, O_CLOEXEC | O_NONBLOCK) != 0)
        std::fprintf(stderr, "niricapture-launch: warning: no UI heartbeat: %s\n", std::strerror(errno));
    else
        setenv("NIRICAPTURE_HEARTBEAT_FD", std::to_string(heartbeatFds[1]).c_str(), 1);
    const pid_t launcher = getpid();
    const pid_t child = fork();
    if (child < 0) {
        const std::string reason = std::strerror(errno);
        cleanupSession(directory, {artifactPath, sessionPath});
        return fail("could not start " + uiPath + ": " + reason);
    }
    if (child == 0) {
        // Die with the launcher even if it is SIGKILLed (audit F03); if the
        // launcher already died between fork and prctl, exit immediately.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != launcher) // reparented, not necessarily to pid 1
            _exit(127);
        if (heartbeatFds[1] >= 0)
            fcntl(heartbeatFds[1], F_SETFD, 0);
        execvp(argumentPointers[0], argumentPointers.data());
        _exit(127);
    }

    if (heartbeatFds[1] >= 0)
        close(heartbeatFds[1]);
    const auto finishSessionFiles = [&] {
        if (options.keep) {
            std::fprintf(stderr, "niricapture-launch: keeping %s\n", directory.c_str());
        } else {
            cleanupSession(directory, {artifactPath, sessionPath});
        }
    };
    const auto uiWaitTimeouts = uiWaitTimeoutsFromEnv();
    int status = 0;
    int receivedSignal = 0;
    const UiWaitOutcome outcome = waitForUiProcess(child, signalPipeFds[0], heartbeatFds[0], uiWaitTimeouts, status, receivedSignal);
    const int waitError = errno;
    if (heartbeatFds[0] >= 0)
        close(heartbeatFds[0]);
    if (signalPipeFds[0] >= 0)
        close(signalPipeFds[0]);
    if (signalPipeFds[1] >= 0)
        close(signalPipeFds[1]);
    g_uiSignalPipeWrite = -1;
    if (outcome == UiWaitOutcome::Error) {
        finishSessionFiles();
        return fail(std::string("waitpid: ") + std::strerror(waitError));
    }
    if (outcome == UiWaitOutcome::Signaled) {
        std::fprintf(stderr, "niricapture-launch: received signal %d; UI terminated\n", receivedSignal);
        finishSessionFiles();
        return 128 + receivedSignal;
    }
    if (outcome == UiWaitOutcome::TimedOut) {
        finishSessionFiles();
        return fail("UI did not exit within " + std::to_string(uiWaitTimeouts.total.count()) + " ms; terminated");
    }
    if (outcome == UiWaitOutcome::Unresponsive) {
        finishSessionFiles();
        return fail("UI stopped responding for " + std::to_string(uiWaitTimeouts.silence.count()) + " ms; terminated");
    }
    const int exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    finishSessionFiles();
    if (exitCode == 127)
        return fail("could not run the UI " + uiPath);
    if (exitCode != 0)
        return fail("UI exited with " + std::to_string(exitCode));
    std::fprintf(stderr, "niricapture-launch: UI exited with 0\n");
    return 0;
}
