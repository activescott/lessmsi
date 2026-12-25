#pragma once

#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_extractor.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lessmsi {

// Shared CLSID string for the LessMSI Windows Shell Namespace Extension:
// {8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}
inline constexpr const char* kLessMsiNseClsidStr = "{8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}";

enum class NseItemKind : uint8_t {
    PackageRoot = 0, // Encodes an absolute .msi/.msm/.msp file path
    Folder      = 1, // Virtual directory inside the package
    MsiFile     = 2, // Regular file from the MSI File table / CAB
    VirtualFile = 3  // Generated virtual file (_Tables/*.csv, _Streams/*, _Registry.reg, _Audit.txt)
};

struct NseEntry {
    NseItemKind kind = NseItemKind::MsiFile;
    std::string name;         // Display name (filename or folder name)
    std::string rel_path;     // Forward-slash path inside package (e.g. "SourceDir/PFiles/PuTTY/putty.exe")
    std::string file_key;     // MSI File.File key (or stream/table identifier for virtual files)
    std::string component;    // MSI Component_
    std::string version;      // MSI File.Version
    uint64_t size = 0;
    uint16_t dos_date = 0;
    uint16_t dos_time = 0;
};

struct NsePidlItem {
    NseItemKind kind = NseItemKind::Folder;
    uint64_t size = 0;
    uint16_t dos_date = 0;
    uint16_t dos_time = 0;
    std::string name;      // Display segment name (or full package path for PackageRoot)
    std::string extra_key; // File key / stream name / table name
};

// Binary PIDL item codec (does not include the leading 2-byte SHITEMID.cb length prefix;
// the returned bytes are the exact payload placed immediately after uint16_t cb).
std::vector<uint8_t> encode_nse_pidl_payload(const NsePidlItem& item);
bool decode_nse_pidl_payload(const uint8_t* payload, size_t payload_len, NsePidlItem& out);

// Cross-platform virtual filesystem view of an .msi / .msm / .msp package used by
// the Windows Shell Namespace Extension (lessmsi-nse.dll) and unit tests.
class NsePackageView {
public:
    bool open(const std::string& package_path, bool msiexec_layout, std::string& error);
    const std::string& package_path() const { return package_path_; }

    // Lists immediate child entries under `folder_rel_path` (empty string = package root).
    std::vector<NseEntry> list_children(const std::string& folder_rel_path) const;

    // Resolves a specific child entry by relative path.
    bool find_entry(const std::string& rel_path, NseEntry& out) const;

    // Reads full file bytes on demand (extracts single MSI file from CAB or generates virtual CSV/.reg/audit).
    bool read_entry_data(const std::string& rel_path, std::vector<uint8_t>& out, std::string& error) const;

    // Extracts an entire virtual folder (or single file) to a real destination directory on disk.
    bool extract_subtree(const std::string& rel_path, const std::string& dest_dir, std::string& error) const;

private:
    std::string package_path_;
    bool msiexec_layout_ = false;
    std::unique_ptr<MsiDatabase> db_;
    std::vector<MsiFileEntry> files_;
    std::vector<NseEntry> all_entries_;
    std::vector<std::string> all_folders_;

    void build_virtual_index();
};

// Thread-safe LRU cache of opened NsePackageView instances so Explorer navigation is instant.
std::shared_ptr<NsePackageView> get_cached_nse_package(const std::string& package_path,
                                                       bool msiexec_layout,
                                                       std::string& error);
void clear_nse_package_cache();

} // namespace lessmsi
