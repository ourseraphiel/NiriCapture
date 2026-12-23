#include "shared/trusted_path.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <cerrno>
#include <cstdint>

namespace {

void require(bool condition, const char* message) {
    if (condition)
        return;

    std::cerr << "trusted path test failed: " << message << '\n';
    std::exit(1);
}

class TempTree {
  public:
    TempTree() {
        std::string pattern = "/tmp/hyprcapture-trusted-path-XXXXXX";
        if (char* result = mkdtemp(pattern.data()))
            root = result;
    }

    ~TempTree() {
        std::error_code ec;
        if (!root.empty())
            std::filesystem::remove_all(root, ec);
    }

    std::filesystem::path root;
};

void setMode(const std::filesystem::path& path, mode_t mode) {
    require(chmod(path.c_str(), mode) == 0, "chmod succeeds");
}

// Grants user 65534 rwx, limited by the given ACL mask.
bool setUserAcl(const std::filesystem::path& path, std::uint16_t mask) {
    struct Entry { std::uint16_t tag, permissions; std::uint32_t id; };
    constexpr std::uint32_t none = 0xffffffff;
    const struct { std::uint32_t version; Entry entries[5]; } acl{
        2, {{0x01, 7, none}, {0x02, 7, 65534}, {0x04, 5, none}, {0x10, mask, none}, {0x20, 5, none}}};
    return setxattr(path.c_str(), "system.posix_acl_access", &acl, sizeof(acl), 0) == 0;
}

} // namespace

int main(int argc, char** argv) {
    // Used by the user-namespace regression to check remapped file owners.
    if (argc == 4 && std::string(argv[1]) == "--probe")
        return hyprcapture::security::trustedExecutablePath(argv[2], argv[3]) ? 0 : 1;

    TempTree tree;
    require(!tree.root.empty(), "temporary tree is created");

    const auto boundary = tree.root / "store";
    const auto package = boundary / "hash-package";
    const auto bin = package / "bin";
    const auto executable = bin / "tool";
    std::filesystem::create_directories(bin);
    std::ofstream(executable) << "#!/bin/sh\n";

    setMode(boundary, 0775);
    setMode(package, 0755);
    setMode(bin, 0755);
    setMode(executable, 0755);

    require(hyprcapture::security::parentChainTrusted(executable, boundary), "immutable boundary stops parent permission checks");
    require(hyprcapture::security::trustedExecutablePath(executable.string(), boundary) == executable.string(),
            "trusted executable under boundary is accepted");
    require(!hyprcapture::security::parentChainTrusted(executable, {}), "writable boundary is rejected without an immutable boundary");

    setMode(bin, 0775);
    require(!hyprcapture::security::trustedExecutablePath(executable.string(), boundary), "writable directory below boundary is rejected");
    setMode(bin, 0755);

    setMode(executable, 0775);
    require(!hyprcapture::security::trustedExecutablePath(executable.string(), boundary), "writable executable is rejected");
    setMode(executable, 0755);

    require(!hyprcapture::security::trustedExecutablePath("", boundary), "empty executable path is rejected");
    require(!hyprcapture::security::trustedExecutablePath("bin/tool", boundary), "relative executable path is rejected");
    require(hyprcapture::security::trustedExecutablePath(executable.string(), boundary) == executable.string(),
            "trusted executable is accepted again after restoring permissions");

    setMode(executable, 0644);
    require(!hyprcapture::security::trustedExecutablePath(executable.string(), boundary), "non-executable file is rejected");
    setMode(executable, 0755);

    const auto directoryCandidate = bin / "directory";
    std::filesystem::create_directory(directoryCandidate);
    setMode(directoryCandidate, 0755);
    require(!hyprcapture::security::trustedExecutablePath(directoryCandidate.string(), boundary),
            "directory candidate is rejected");

    const auto link = bin / "tool-link";
    std::filesystem::create_symlink(executable, link);
    require(hyprcapture::security::trustedExecutablePath(link.string(), boundary) == executable.string(),
            "trusted symlink resolves to the executable");
    setMode(executable, 0775);
    require(!hyprcapture::security::trustedExecutablePath(link.string(), boundary),
            "symlink to a writable executable is rejected");
    setMode(executable, 0755);

    // An ACL's mask is stored in the group mode bits, so the mode check already
    // sees every effective write grant to another user or group (audit F11).
    for (const auto& path : {bin, executable}) {
        if (!setUserAcl(path, 7)) {
            require(errno == ENOTSUP, "ACL can be set");
            std::cout << "no ACL support here; ACL cases skipped\n";
            break;
        }
        require(!hyprcapture::security::trustedExecutablePath(executable.string(), boundary), "ACL write grant is rejected");
        require(setUserAcl(path, 5), "ACL mask can be restricted");
        require(hyprcapture::security::trustedExecutablePath(executable.string(), boundary).has_value(),
                "ACL write grant disabled by the mask is accepted");
        require(removexattr(path.c_str(), "system.posix_acl_access") == 0, "ACL can be removed");
        setMode(path, 0755);
    }

    std::cout << "hyprcapture trusted path tests passed\n";
    return 0;
}
