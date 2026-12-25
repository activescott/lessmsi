#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace lessmsi {

struct CfbfEntry {
    uint32_t id = 0;
    std::u16string raw_name_u16;
    std::string raw_name_utf8;
    std::string decoded_name; // MSI base64-decoded name
    bool is_table = false;    // true if MSI table prefix (U+4840) was present
    uint8_t object_type = 0;  // 1=storage, 2=stream, 5=root
    uint32_t start_sector = 0;
    uint64_t size = 0;
    int32_t parent_id = -1;
};

struct SummaryInfo {
    uint16_t codepage = 1252;
    std::string title;
    std::string subject;
    std::string author;
    std::string keywords;
    std::string comments;
    std::string template_val;
    std::string last_saved_by;
    std::string revision_number;
    std::string creating_app;
    std::string create_time;
    std::string last_save_time;
    int32_t page_count = 0;
    int32_t word_count = 0;
    int32_t char_count = 0;
    int32_t security = 0;
    std::map<std::string, std::string> all_properties;
};

// Pure C++ Microsoft Compound File Binary Format (OLE2 Structured Storage) reader.
// Supports CFBF v3 (512-byte sectors) and v4 (4096-byte sectors), FAT, DIFAT, MiniFAT,
// MSI 6-bit Base64 stream name decoding, and SummaryInformation property sets.
class CfbfReader {
public:
    bool open(const std::string& file_path, std::string& error);
    bool open_memory(std::vector<uint8_t> data, std::string& error);

    const std::vector<CfbfEntry>& entries() const { return entries_; }

    // Find entry in root storage by decoded MSI name (table or stream)
    const CfbfEntry* find_root_table(const std::string& table_name) const;
    const CfbfEntry* find_root_stream(const std::string& stream_name) const;
    const CfbfEntry* find_root_stream_ci(const std::string& stream_name) const;
    const CfbfEntry* find_root_entry_raw(const std::string& raw_utf8_name) const;

    // List all root streams (excluding MSI tables and SummaryInformation)
    std::vector<const CfbfEntry*> list_user_streams() const;
    // List all root substorages (e.g., transforms inside .msp files)
    std::vector<const CfbfEntry*> list_substorages() const;
    // List all child streams across the whole file (including substorages, useful for .msp)
    std::vector<const CfbfEntry*> list_all_streams() const;
    // List direct children of a specific storage ID (e.g. an embedded .mst transform inside .msp)
    std::vector<const CfbfEntry*> list_children_of(int32_t parent_id) const;

    // Read stream bytes into out buffer
    bool read_stream(const CfbfEntry& entry, std::vector<uint8_t>& out, std::string& error) const;

    // Parse \x05SummaryInformation stream if present
    bool read_summary_info(SummaryInfo& info, std::string& error) const;

    // Raw Root Entry 16-byte CLSID (preserved when rewriting MSI/MSM/MSP)
    const uint8_t* root_clsid() const { return root_clsid_; }

    // MSI 6-bit Base64 stream name decoder/encoder
    static std::string decode_msi_name(const std::u16string& raw, bool& is_table);
    static std::u16string encode_msi_name(const std::string& name, bool is_table);

private:
    bool parse(std::string& error);
    bool read_sector_chain(uint32_t start_sector, uint64_t expected_size,
                           std::vector<uint8_t>& out, std::string& error) const;
    bool read_mini_chain(uint32_t start_sector, uint64_t expected_size,
                         std::vector<uint8_t>& out, std::string& error) const;
    void assign_parents_recursive(uint32_t node_id, int32_t parent_id, std::vector<bool>& visited);

    std::vector<uint8_t> data_;
    uint8_t root_clsid_[16]{};
    uint16_t major_version_ = 3;
    uint32_t sector_size_ = 512;
    uint32_t mini_sector_size_ = 64;
    uint32_t mini_cutoff_ = 4096;
    uint32_t first_dir_sector_ = 0;
    uint32_t first_minifat_sector_ = 0xFFFFFFFEu;
    uint32_t num_minifat_sectors_ = 0;
    uint32_t first_difat_sector_ = 0xFFFFFFFEu;
    uint32_t num_difat_sectors_ = 0;

    std::vector<uint32_t> fat_;
    std::vector<uint32_t> minifat_;
    std::vector<uint8_t> mini_stream_;
    std::vector<CfbfEntry> entries_;
};

} // namespace lessmsi
