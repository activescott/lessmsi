#include <lessmsi/msi_db.hpp>
#include <lessmsi/hash_json.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <cstring>

namespace lessmsi {

namespace {

uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd24(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16);
}

uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// MSI _Columns.Type bit flags (per Windows Installer / Wine spec)
constexpr uint16_t kColUnknown     = 0x0100u; // Always set on valid columns
constexpr uint16_t kColLocalizable = 0x0200u;
constexpr uint16_t kColValid       = 0x0400u; // Set on text strings & 2-byte ints; CLEAR on binary streams (0x0900)
constexpr uint16_t kColString      = 0x0800u; // Set on text strings (0x0C00+) AND binary streams (0x0900)
constexpr uint16_t kColNullable    = 0x1000u;
constexpr uint16_t kColKey         = 0x2000u;

MsiColumn make_column(const std::string& name, int32_t number, uint16_t type, bool long_str_refs) {
    MsiColumn c;
    c.name = name;
    c.number = number;
    c.type = type;
    c.is_nullable = (type & kColNullable) != 0;
    c.is_primary_key = (type & kColKey) != 0;

    if ((type & kColString) != 0) {
        if ((type & kColValid) == 0 && (type & 0xFFu) == 0) {
            // Binary / object stream column (v0 / V0, e.g. 0x0900 or 0x1900)
            c.is_stream = true;
            c.byte_width = 0; // Stored in external CFBF stream <Table>.<Key>, 0 bytes in table stream
        } else {
            // Normal string column (0x0C00..0x3FFF)
            c.is_string = true;
            c.byte_width = long_str_refs ? 3 : 2;
        }
    } else {
        c.is_integer = true;
        uint8_t sz = static_cast<uint8_t>(type & 0xFFu);
        c.byte_width = (sz == 2) ? 2 : 4;
    }
    return c;
}

} // namespace

std::string MsiValue::as_string() const {
    switch (kind) {
        case Kind::Null:      return {};
        case Kind::Integer:   return std::to_string(int_val);
        case Kind::String:    return str_val;
        case Kind::StreamRef: return str_val;
    }
    return {};
}

int32_t MsiValue::as_int(int32_t def) const {
    if (kind == Kind::Integer) return int_val;
    if (kind == Kind::String && !str_val.empty()) {
        try { return std::stoi(str_val); } catch (...) { return def; }
    }
    return def;
}

int MsiTable::column_index(const std::string& col_name) const {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == col_name) return static_cast<int>(i);
    }
    for (size_t i = 0; i < columns.size(); ++i) {
        if (iequals_ascii(columns[i].name, col_name)) return static_cast<int>(i);
    }
    return -1;
}

std::string MsiTable::to_csv() const {
    std::string out;
    for (size_t i = 0; i < columns.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += columns[i].name;
    }
    out.push_back('\n');
    for (const auto& row : rows) {
        for (size_t i = 0; i < row.size(); ++i) {
            if (i > 0) out.push_back(',');
            std::string val = row[i].as_string();
            bool needs_quote = (val.find(',') != std::string::npos ||
                                val.find('\n') != std::string::npos ||
                                val.find('\r') != std::string::npos);
            if (needs_quote) {
                out.push_back('"');
                out += val;
                out.push_back('"');
            } else {
                out += val;
            }
        }
        out.push_back('\n');
    }
    return out;
}

std::string MsiTable::to_json() const {
    std::string out = "{\n  \"table\": " + json_quote(name) + ",\n  \"columns\": [";
    for (size_t i = 0; i < columns.size(); ++i) {
        if (i > 0) out += ", ";
        out += json_quote(columns[i].name);
    }
    out += "],\n  \"rows\": [\n";
    for (size_t r = 0; r < rows.size(); ++r) {
        if (r > 0) out += ",\n";
        out += "    {";
        for (size_t c = 0; c < rows[r].size() && c < columns.size(); ++c) {
            if (c > 0) out += ", ";
            out += json_quote(columns[c].name) + ": ";
            const auto& v = rows[r][c];
            if (v.kind == MsiValue::Kind::Null) {
                out += "null";
            } else if (v.kind == MsiValue::Kind::Integer) {
                out += std::to_string(v.int_val);
            } else {
                out += json_quote(v.str_val);
            }
        }
        out += "}";
    }
    out += "\n  ]\n}\n";
    return out;
}

bool MsiDatabase::open(const std::string& file_path, std::string& error) {
    path_ = file_path;
    if (!cfbf_.open(file_path, error)) {
        return false;
    }
    if (!load_string_pool(error)) return false;
    if (!load_schema(error)) return false;
    return true;
}

bool MsiDatabase::open_memory(std::vector<uint8_t> data, const std::string& display_path, std::string& error) {
    path_ = display_path;
    if (!cfbf_.open_memory(std::move(data), error)) {
        return false;
    }
    if (!load_string_pool(error)) return false;
    if (!load_schema(error)) return false;
    return true;
}

const std::string& MsiDatabase::get_string(uint32_t id) const {
    static const std::string kEmpty;
    if (id == 0 || id >= strings_.size()) return kEmpty;
    return strings_[id];
}

bool MsiDatabase::load_string_pool(std::string& error) {
    strings_.clear();
    strings_.emplace_back(); // index 0 = empty string
    codepage_ = 1252;
    long_string_refs_ = false;

    const CfbfEntry* pool_e = cfbf_.find_root_table("_StringPool");
    const CfbfEntry* data_e = cfbf_.find_root_table("_StringData");
    if (!pool_e || !data_e) {
        // Some .msp files have minimal or empty string pools; check gracefully
        return true;
    }

    std::vector<uint8_t> pool_buf, data_buf;
    if (!cfbf_.read_stream(*pool_e, pool_buf, error)) return false;
    if (!cfbf_.read_stream(*data_e, data_buf, error)) return false;

    if (pool_buf.size() < 4) return true;

    codepage_ = rd16(pool_buf.data());
    uint16_t flags = rd16(pool_buf.data() + 2);
    long_string_refs_ = (flags & 0x8000u) != 0;

    size_t data_pos = 0;
    size_t pool_pos = 4;
    while (pool_pos + 4 <= pool_buf.size()) {
        uint16_t len_lo = rd16(pool_buf.data() + pool_pos);
        uint16_t refcnt = rd16(pool_buf.data() + pool_pos + 2);
        pool_pos += 4;

        uint32_t str_len = len_lo;
        if (len_lo == 0 && refcnt != 0) {
            // Extended (>64KB) string: next 4 bytes hold full uint32 length
            if (pool_pos + 4 > pool_buf.size()) break;
            str_len = rd32(pool_buf.data() + pool_pos);
            pool_pos += 4;
        }

        if (len_lo == 0 && refcnt == 0) {
            strings_.emplace_back();
            continue;
        }

        if (data_pos + str_len > data_buf.size()) {
            str_len = static_cast<uint32_t>(data_buf.size() - data_pos);
        }
        strings_.push_back(codepage_to_utf8(data_buf.data() + data_pos, str_len, codepage_));
        data_pos += str_len;
    }
    return true;
}

bool MsiDatabase::load_schema(std::string& error) {
    schema_.clear();
    table_list_.clear();

    // Bootstrap built-in _Tables and _Columns schemas
    schema_["_Tables"] = {
        make_column("Name", 1, 0x2D40u, long_string_refs_)
    };
    schema_["_Columns"] = {
        make_column("Table", 1, 0x2D40u, long_string_refs_),
        make_column("Number", 2, 0x2502u, long_string_refs_),
        make_column("Name", 3, 0x0D40u, long_string_refs_),
        make_column("Type", 4, 0x0502u, long_string_refs_)
    };

    // Read _Columns to populate every table's schema
    MsiTable cols_table;
    if (cfbf_.find_root_table("_Columns")) {
        if (!read_table("_Columns", cols_table, error)) {
            return false;
        }
        for (const auto& row : cols_table.rows) {
            if (row.size() < 4) continue;
            std::string tbl = row[0].as_string();
            int32_t col_num = row[1].as_int();
            std::string col_name = row[2].as_string();
            uint16_t col_type = static_cast<uint16_t>(row[3].as_int());
            if (!tbl.empty()) {
                schema_[tbl].push_back(make_column(col_name, col_num, col_type, long_string_refs_));
            }
        }
        for (auto& kv : schema_) {
            std::sort(kv.second.begin(), kv.second.end(),
                      [](const MsiColumn& a, const MsiColumn& b) { return a.number < b.number; });
        }
    }

    // Read _Tables if present
    if (cfbf_.find_root_table("_Tables")) {
        MsiTable tbls;
        if (read_table("_Tables", tbls, error)) {
            for (const auto& row : tbls.rows) {
                if (!row.empty()) {
                    std::string tname = row[0].as_string();
                    if (!tname.empty()) table_list_.push_back(tname);
                }
            }
        }
    }

    // Also include any schema tables not explicitly listed in _Tables
    for (const auto& kv : schema_) {
        if (kv.first == "_Tables" || kv.first == "_Columns") continue;
        if (std::find(table_list_.begin(), table_list_.end(), kv.first) == table_list_.end()) {
            table_list_.push_back(kv.first);
        }
    }
    std::sort(table_list_.begin(), table_list_.end());
    return true;
}

std::vector<std::string> MsiDatabase::table_names() const {
    return table_list_;
}

bool MsiDatabase::table_exists(const std::string& name) const {
    if (name == "_Tables" || name == "_Columns" || name == "_Streams" || name == "_Storages") {
        return true;
    }
    return schema_.find(name) != schema_.end();
}

bool MsiDatabase::read_table(const std::string& name, MsiTable& out, std::string& error) const {
    out = MsiTable{};
    out.name = name;

    // Virtual table _Streams
    if (name == "_Streams") {
        out.columns = {
            make_column("Name", 1, 0x283Eu, long_string_refs_),
            make_column("Data", 2, 0x0900u, long_string_refs_)
        };
        for (const auto* e : cfbf_.list_user_streams()) {
            MsiValue vname;
            vname.kind = MsiValue::Kind::String;
            vname.str_val = e->decoded_name;
            MsiValue vdata;
            vdata.kind = MsiValue::Kind::StreamRef;
            vdata.str_val = "[Binary Data: " + std::to_string(e->size) + " bytes]";
            out.rows.push_back({std::move(vname), std::move(vdata)});
        }
        return true;
    }

    // Virtual table _Storages
    if (name == "_Storages") {
        out.columns = {
            make_column("Name", 1, 0x283Eu, long_string_refs_),
            make_column("Data", 2, 0x0900u, long_string_refs_)
        };
        for (const auto* e : cfbf_.list_substorages()) {
            MsiValue vname;
            vname.kind = MsiValue::Kind::String;
            vname.str_val = e->decoded_name;
            MsiValue vdata;
            vdata.kind = MsiValue::Kind::StreamRef;
            vdata.str_val = "[Substorage]";
            out.rows.push_back({std::move(vname), std::move(vdata)});
        }
        return true;
    }

    auto sit = schema_.find(name);
    if (sit == schema_.end()) {
        error = "Table '" + name + "' does not exist in MSI database.";
        return false;
    }
    out.columns = sit->second;

    const CfbfEntry* entry = cfbf_.find_root_table(name);
    if (!entry) {
        // Table is defined in schema with 0 rows (no stream present)
        return true;
    }

    std::vector<uint8_t> buf;
    if (!cfbf_.read_stream(*entry, buf, error)) {
        return false;
    }
    if (buf.empty()) return true;

    size_t row_bytes = 0;
    for (const auto& c : out.columns) {
        row_bytes += c.byte_width;
    }
    if (row_bytes == 0) return true;

    if (buf.size() % row_bytes != 0) {
        error = "Corrupt table stream '" + name + "' (size " + std::to_string(buf.size()) +
                " not divisible by row stride " + std::to_string(row_bytes) + ").";
        return false;
    }

    size_t num_rows = buf.size() / row_bytes;
    out.rows.resize(num_rows, std::vector<MsiValue>(out.columns.size()));

    // MSI table streams store data COLUMN-MAJOR:
    // Column 0 for all N rows, then Column 1 for all N rows, etc.
    size_t offset = 0;
    for (size_t col_idx = 0; col_idx < out.columns.size(); ++col_idx) {
        const auto& col = out.columns[col_idx];
        if (col.is_stream) {
            for (size_t r = 0; r < num_rows; ++r) {
                out.rows[r][col_idx].kind = MsiValue::Kind::StreamRef;
                out.rows[r][col_idx].str_val = "[Binary Data]";
            }
            continue;
        }
        for (size_t r = 0; r < num_rows; ++r) {
            const uint8_t* p = buf.data() + offset;
            offset += col.byte_width;
            MsiValue& v = out.rows[r][col_idx];
            if (col.is_string) {
                uint32_t sid = (col.byte_width == 3) ? rd24(p) : rd16(p);
                if (sid == 0) {
                    v.kind = MsiValue::Kind::Null;
                } else {
                    v.kind = MsiValue::Kind::String;
                    v.str_val = get_string(sid);
                }
            } else if (col.is_integer) {
                if (col.byte_width == 2) {
                    uint16_t raw = rd16(p);
                    if (raw == 0) {
                        v.kind = MsiValue::Kind::Null;
                    } else {
                        v.kind = MsiValue::Kind::Integer;
                        v.int_val = static_cast<int32_t>(raw) - 0x8000;
                    }
                } else {
                    uint32_t raw = rd32(p);
                    if (raw == 0) {
                        v.kind = MsiValue::Kind::Null;
                    } else {
                        v.kind = MsiValue::Kind::Integer;
                        v.int_val = static_cast<int32_t>(raw ^ 0x80000000u);
                    }
                }
            }
        }
    }
    return true;
}

bool MsiDatabase::read_table_stream(const std::string& table_name, const std::string& key,
                                    std::vector<uint8_t>& out, std::string& error) const {
    std::string stream_name = table_name + "." + key;
    return read_raw_stream(stream_name, out, error);
}

bool MsiDatabase::read_raw_stream(const std::string& stream_name, std::vector<uint8_t>& out, std::string& error) const {
    const CfbfEntry* e = cfbf_.find_root_stream_ci(stream_name);
    if (!e) {
        error = "Stream '" + stream_name + "' not found in package.";
        return false;
    }
    return cfbf_.read_stream(*e, out, error);
}

bool MsiDatabase::summary_info(SummaryInfo& out, std::string& error) const {
    return cfbf_.read_summary_info(out, error);
}

bool MsiDatabase::get_version(std::string& version_out) const {
    version_out.clear();
    std::string err;

    // 1. Standard MSI: Property table -> ProductVersion
    if (table_exists("Property")) {
        MsiTable prop;
        if (read_table("Property", prop, err)) {
            int pcol = prop.column_index("Property");
            int vcol = prop.column_index("Value");
            if (pcol >= 0 && vcol >= 0) {
                for (const auto& row : prop.rows) {
                    if (iequals_ascii(row[pcol].as_string(), "ProductVersion")) {
                        version_out = row[vcol].as_string();
                        return true;
                    }
                }
            }
        }
    }

    // 2. Merge Module (.msm): ModuleSignature table -> Version (#216)
    if (table_exists("ModuleSignature")) {
        MsiTable ms;
        if (read_table("ModuleSignature", ms, err)) {
            int vcol = ms.column_index("Version");
            if (vcol >= 0 && !ms.rows.empty()) {
                version_out = ms.rows[0][vcol].as_string();
                if (!version_out.empty()) return true;
            }
        }
    }

    // 3. Windows Installer Patch (.msp): MsiPatchMetadata table
    if (table_exists("MsiPatchMetadata")) {
        MsiTable pm;
        if (read_table("MsiPatchMetadata", pm, err)) {
            int pcol = pm.column_index("Property");
            int vcol = pm.column_index("Value");
            if (pcol >= 0 && vcol >= 0) {
                for (const auto& row : pm.rows) {
                    if (iequals_ascii(row[pcol].as_string(), "DisplayName") ||
                        iequals_ascii(row[pcol].as_string(), "TargetProductName")) {
                        version_out = row[vcol].as_string();
                        if (!version_out.empty()) return true;
                    }
                }
            }
        }
    }

    return false;
}

} // namespace lessmsi
