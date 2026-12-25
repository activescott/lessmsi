#pragma once

#include <lessmsi/msi_db.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace lessmsi {

struct CabWriteFile {
    std::string filename;
    std::vector<uint8_t> data;
    uint16_t dos_date = 0x5821; // 2024-01-01 default
    uint16_t dos_time = 0x0000;
    uint16_t attribs = 0x0020;  // Archive
};

// Pure C++ MS-CAB (NONE / MSZIP) writer and CFBF/OLE2 writer for MSI editing & repacking (#2, #110, #151)
class MsiEditor {
public:
    // Build a valid MS-CAB archive in memory using MSZIP (compress=true) or NONE (compress=false).
    static bool build_cab(const std::vector<CabWriteFile>& files, bool compress_mszip,
                          std::vector<uint8_t>& cab_out, std::string& error);

    // Clear the msidbCustomActionTypeNoImpersonate (0x0800) flag in CustomAction table (#2).
    static bool patch_no_impersonate(const std::string& in_msi, const std::string& out_msi,
                                     int& patched_count, std::string& error);

    // Set or add a Property value inside an MSI package.
    static bool set_property(const std::string& in_msi, const std::string& out_msi,
                             const std::string& prop_name, const std::string& prop_value,
                             std::string& error);

    // Replace a file inside an embedded CAB (or Binary stream) and update File.FileSize (#110).
    static bool replace_file(const std::string& in_msi, const std::string& out_msi,
                             const std::string& target_file_or_key,
                             const std::string& replacement_disk_path,
                             std::string& error);

    // Recompress embedded CABs (MSZIP when smaller) and compact CFBF sectors to reduce MSI size (#151).
    static bool recompress(const std::string& in_msi, const std::string& out_msi,
                           uint64_t& old_size, uint64_t& new_size,
                           std::string& error);
};

} // namespace lessmsi
