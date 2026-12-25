#pragma once

#include <lessmsi/cfbf.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace lessmsi {

struct MsiColumn {
    std::string name;
    int32_t number = 0;      // 1-based column ordinal
    uint16_t type = 0;       // MSI _Columns.Type bitmask
    bool is_integer = false;
    bool is_string = false;
    bool is_stream = false;
    bool is_nullable = false;
    bool is_primary_key = false;
    uint8_t byte_width = 0;  // Bytes stored per row in table stream (0 for binary stream cols)
};

struct MsiValue {
    enum class Kind { Null, Integer, String, StreamRef };
    Kind kind = Kind::Null;
    int32_t int_val = 0;
    std::string str_val;

    std::string as_string() const;
    int32_t as_int(int32_t def = 0) const;
    bool is_null() const { return kind == Kind::Null; }
};

struct MsiTable {
    std::string name;
    std::vector<MsiColumn> columns;
    std::vector<std::vector<MsiValue>> rows;

    int column_index(const std::string& col_name) const;
    std::string to_csv() const;
    std::string to_json() const;
};

// Pure C++ Windows Installer (.msi / .msm / .msp) database reader.
// Zero dependency on msi.dll — works identically on Linux, Windows x64/x86, and Wine.
class MsiDatabase {
public:
    bool open(const std::string& file_path, std::string& error);
    bool open_memory(std::vector<uint8_t> data, const std::string& display_path, std::string& error);

    const std::string& path() const { return path_; }
    uint16_t codepage() const { return codepage_; }
    bool long_string_refs() const { return long_string_refs_; }
    const std::vector<std::string>& string_pool() const { return strings_; }
    const CfbfReader& storage() const { return cfbf_; }

    // List all tables present in the database (including _Tables, _Columns, _Streams, _Storages)
    std::vector<std::string> table_names() const;
    bool table_exists(const std::string& name) const;

    // Read a table's columns and all rows
    bool read_table(const std::string& name, MsiTable& out, std::string& error) const;

    // Read a binary stream belonging to a table row (e.g. Binary.<Name>)
    bool read_table_stream(const std::string& table_name, const std::string& key,
                           std::vector<uint8_t>& out, std::string& error) const;

    // Read a raw OLE stream from the package by decoded name (case-sensitive or insensitive)
    bool read_raw_stream(const std::string& stream_name, std::vector<uint8_t>& out, std::string& error) const;

    // Read OLE SummaryInformation
    bool summary_info(SummaryInfo& out, std::string& error) const;

    // Returns ProductVersion (MSI), ModuleSignature.Version (MSM), or PatchVersion (MSP)
    bool get_version(std::string& version_out) const;

private:
    bool load_string_pool(std::string& error);
    bool load_schema(std::string& error);
    const std::string& get_string(uint32_t id) const;

    std::string path_;
    CfbfReader cfbf_;
    uint16_t codepage_ = 1252;
    bool long_string_refs_ = false; // true => 3-byte string IDs, false => 2-byte string IDs
    std::vector<std::string> strings_; // 1-based (index 0 is "")
    std::map<std::string, std::vector<MsiColumn>> schema_;
    std::vector<std::string> table_list_;
};

} // namespace lessmsi
