#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/cab_reader.hpp>
#include <lessmsi/hash_json.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace lessmsi {

namespace {

std::string escape_reg_str(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string utf8_to_reg_hex_u16(const std::string& s, bool double_null) {
    auto u16 = utf8_to_utf16(s);
    std::ostringstream oss;
    bool first = true;
    auto emit_u16 = [&](uint16_t ch) {
        uint8_t lo = static_cast<uint8_t>(ch & 0xFFu);
        uint8_t hi = static_cast<uint8_t>((ch >> 8) & 0xFFu);
        char b[8];
        if (!first) oss << ',';
        std::snprintf(b, sizeof(b), "%02x,%02x", lo, hi);
        oss << b;
        first = false;
    };
    for (char16_t ch : u16) emit_u16(static_cast<uint16_t>(ch));
    emit_u16(0);
    if (double_null) emit_u16(0);
    return oss.str();
}

std::string expand_msi_props(const std::string& text, const std::unordered_map<std::string, std::string>& props) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '[') {
            size_t close = text.find(']', i + 1);
            if (close != std::string::npos) {
                std::string key = text.substr(i + 1, close - i - 1);
                auto it = props.find(key);
                if (it != props.end()) {
                    out += it->second;
                    i = close + 1;
                    continue;
                }
            }
        }
        out.push_back(text[i++]);
    }
    return out;
}

std::string root_num_to_hive(int32_t root) {
    switch (root) {
        case 0:  return "HKEY_CLASSES_ROOT";
        case 1:  return "HKEY_CURRENT_USER";
        case 2:  return "HKEY_LOCAL_MACHINE";
        case 3:  return "HKEY_USERS";
        default: return "HKEY_LOCAL_MACHINE"; // -1 = per-machine or per-user default
    }
}

uint16_t rd16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

// ============================================================================
// 1. Export Registry table to .reg (#54)
// ============================================================================

std::string MsiInspector::export_registry_reg(const MsiDatabase& db, bool expand_properties) {
    std::ostringstream out;
    out << "Windows Registry Editor Version 5.00\r\n";
    out << "; Exported by LessMSI from " << db.path() << "\r\n\r\n";

    if (!db.table_exists("Registry")) {
        out << "; (No Registry table present in this package)\r\n";
        return out.str();
    }

    std::unordered_map<std::string, std::string> props;
    std::string err;
    if (expand_properties && db.table_exists("Property")) {
        MsiTable pt;
        if (db.read_table("Property", pt, err)) {
            int cp = pt.column_index("Property");
            int cv = pt.column_index("Value");
            if (cp >= 0 && cv >= 0) {
                for (const auto& r : pt.rows) {
                    props[r[cp].as_string()] = r[cv].as_string();
                }
            }
        }
    }

    MsiTable reg;
    if (!db.read_table("Registry", reg, err)) {
        out << "; Error reading Registry table: " << err << "\r\n";
        return out.str();
    }

    int c_root = reg.column_index("Root");
    int c_key  = reg.column_index("Key");
    int c_name = reg.column_index("Name");
    int c_val  = reg.column_index("Value");
    if (c_root < 0 || c_key < 0) return out.str();

    // Group entries by full registry key path
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> grouped;
    for (const auto& r : reg.rows) {
        std::string hive = root_num_to_hive(r[c_root].as_int(-1));
        std::string key = r[c_key].as_string();
        if (expand_properties) key = expand_msi_props(key, props);
        std::string full_key = hive + "\\" + key;

        std::string name = (c_name >= 0) ? r[c_name].as_string() : "";
        std::string val  = (c_val >= 0)  ? r[c_val].as_string()  : "";
        if (expand_properties) {
            name = expand_msi_props(name, props);
            val = expand_msi_props(val, props);
        }

        if (name == "+" || name == "*" || name == "-") {
            // Key creation/deletion sentinel (no value)
            grouped[full_key];
            continue;
        }
        grouped[full_key].emplace_back(name, val);
    }

    for (const auto& kv : grouped) {
        out << "[" << kv.first << "]\r\n";
        for (const auto& nv : kv.second) {
            const std::string& name = nv.first;
            const std::string& val = nv.second;
            std::string lhs = name.empty() ? "@" : ("\"" + escape_reg_str(name) + "\"");

            if (val.size() >= 2 && val[0] == '#' && val[1] == '#') {
                // Escaped literal '#'
                out << lhs << "=\"" << escape_reg_str(val.substr(1)) << "\"\r\n";
            } else if (val.size() >= 2 && val[0] == '#' && (val[1] == 'x' || val[1] == 'X')) {
                // REG_BINARY (#xAABBCC...)
                std::string hex = val.substr(2);
                out << lhs << "=hex:";
                for (size_t i = 0; i + 1 < hex.size(); i += 2) {
                    if (i > 0) out << ',';
                    out << hex[i] << hex[i + 1];
                }
                out << "\r\n";
            } else if (val.size() >= 2 && val[0] == '#' && val[1] == '%') {
                // REG_EXPAND_SZ
                out << lhs << "=hex(2):" << utf8_to_reg_hex_u16(val.substr(2), false) << "\r\n";
            } else if (val.size() >= 2 && val[0] == '#') {
                // REG_DWORD (#12345)
                uint32_t dw = 0;
                try { dw = static_cast<uint32_t>(std::stoul(val.substr(1))); } catch (...) {}
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%08x", dw);
                out << lhs << "=dword:" << buf << "\r\n";
            } else if (val.find("[~]") != std::string::npos) {
                // REG_MULTI_SZ
                std::string m = val;
                size_t p = 0;
                while ((p = m.find("[~]", p)) != std::string::npos) {
                    m.replace(p, 3, std::string(1, '\0'));
                    ++p;
                }
                std::ostringstream hex;
                bool first = true;
                for (unsigned char c : m) {
                    char b[8];
                    if (!first) hex << ',';
                    std::snprintf(b, sizeof(b), "%02x,00", static_cast<unsigned>(c));
                    hex << b;
                    first = false;
                }
                if (!first) hex << ',';
                hex << "00,00,00,00";
                out << lhs << "=hex(7):" << hex.str() << "\r\n";
            } else {
                // REG_SZ
                out << lhs << "=\"" << escape_reg_str(val) << "\"\r\n";
            }
        }
        out << "\r\n";
    }
    return out.str();
}

// ============================================================================
// 2. Dump all MSI tables to directory (#45)
// ============================================================================

bool MsiInspector::dump_all_tables(const MsiDatabase& db, const std::string& out_dir,
                                   bool as_json, int& tables_written, std::string& error) {
    tables_written = 0;
    if (!create_directories_long(out_dir, error)) return false;

    auto tables = db.table_names();
    tables.push_back("_Streams");
    tables.push_back("_Storages");

    char sep =
#ifdef _WIN32
        '\\';
#else
        '/';
#endif
    std::string base = out_dir;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();

    for (const auto& tname : tables) {
        MsiTable tbl;
        std::string terr;
        if (!db.read_table(tname, tbl, terr)) continue;
        std::string content = as_json ? tbl.to_json() : tbl.to_csv();
        std::string ext = as_json ? ".json" : ".csv";
        std::string dest = base + sep + MsiExtractor::sanitize_binary_stream_name(tname) + ext;
        if (!write_file_long(dest, reinterpret_cast<const uint8_t*>(content.data()),
                             content.size(), 0, 0, 0, error)) {
            return false;
        }
        ++tables_written;
    }
    return true;
}

// ============================================================================
// 3. Security & CustomAction Audit (including NoImpersonate #2 & script extract)
// ============================================================================

AuditReport MsiInspector::audit(const MsiDatabase& db, const std::string& extract_scripts_dir) {
    AuditReport rep;
    rep.package_path = db.path();
    db.get_version(rep.package_version);

    // Check Authenticode digital signature stream & tables
    for (const auto& e : db.storage().entries()) {
        if (e.object_type == 2 && e.parent_id == 0 &&
            (e.decoded_name.find("DigitalSignature") != std::string::npos ||
             e.raw_name_utf8.find("DigitalSignature") != std::string::npos)) {
            rep.has_digital_signature = true;
            break;
        }
    }
    std::string err;
    if (db.table_exists("MsiDigitalCertificate")) {
        MsiTable t;
        if (db.read_table("MsiDigitalCertificate", t, err)) {
            rep.digital_cert_count = static_cast<int>(t.rows.size());
        }
    }
    if (db.table_exists("MsiFileHash")) {
        MsiTable t;
        if (db.read_table("MsiFileHash", t, err)) {
            rep.file_hash_count = static_cast<int>(t.rows.size());
        }
    }

    // Validate directory table health (#321)
    std::vector<MsiFileEntry> files;
    if (!MsiExtractor::load_files(db, files, err)) {
        rep.directory_graph_valid = false;
        rep.directory_graph_error = err;
    }

    // Inspect CustomAction table
    if (db.table_exists("CustomAction")) {
        MsiTable ca;
        if (db.read_table("CustomAction", ca, err)) {
            int c_act = ca.column_index("Action");
            int c_typ = ca.column_index("Type");
            int c_src = ca.column_index("Source");
            int c_tgt = ca.column_index("Target");

            for (const auto& r : ca.rows) {
                CustomActionFinding f;
                f.action = (c_act >= 0) ? r[c_act].as_string() : "";
                f.type   = (c_typ >= 0) ? r[c_typ].as_int()    : 0;
                f.source = (c_src >= 0) ? r[c_src].as_string() : "";
                f.target = (c_tgt >= 0) ? r[c_tgt].as_string() : "";

                int base_type = f.type & 0x3F;
                switch (base_type) {
                    case 1:  f.kind_desc = "DLL (Binary table)"; f.is_executable = true; break;
                    case 2:  f.kind_desc = "EXE (Binary table)"; f.is_executable = true; break;
                    case 5:  f.kind_desc = "JScript (Binary table)"; f.is_script = true; break;
                    case 6:  f.kind_desc = "VBScript (Binary table)"; f.is_script = true; break;
                    case 17: f.kind_desc = "DLL (Installed file)"; f.is_executable = true; break;
                    case 18: f.kind_desc = "EXE (Installed file)"; f.is_executable = true; break;
                    case 19: f.kind_desc = "Error text"; break;
                    case 21: f.kind_desc = "JScript (Installed file)"; f.is_script = true; break;
                    case 22: f.kind_desc = "VBScript (Installed file)"; f.is_script = true; break;
                    case 34: f.kind_desc = "EXE (Directory command)"; f.is_executable = true; break;
                    case 35: f.kind_desc = "Set Directory"; break;
                    case 37: f.kind_desc = "JScript (Inline text)"; f.is_script = true; break;
                    case 38: f.kind_desc = "VBScript (Inline text)"; f.is_script = true; break;
                    case 50: f.kind_desc = "EXE (Property path)"; f.is_executable = true; break;
                    case 51: f.kind_desc = "Set Property"; break;
                    case 53: f.kind_desc = "JScript (Property)"; f.is_script = true; break;
                    case 54: f.kind_desc = "VBScript (Property)"; f.is_script = true; break;
                    default: f.kind_desc = "Type " + std::to_string(base_type); break;
                }

                if (f.type & 0x0040) f.flags.push_back("Continue");
                if (f.type & 0x0080) f.flags.push_back("Async");
                if (f.type & 0x0100) f.flags.push_back("Rollback");
                if (f.type & 0x0200) f.flags.push_back("Commit");
                if (f.type & 0x0400) f.flags.push_back("InScript/Deferred");
                if (f.type & 0x0800) {
                    f.flags.push_back("NoImpersonate(SYSTEM)");
                    f.no_impersonate = true;
                    rep.elevated_action_count++;
                }
                if (f.type & 0x1000) f.flags.push_back("TSAware");
                if (f.type & 0x2000) f.flags.push_back("HideTarget");

                if (f.is_script) rep.script_action_count++;

                if (f.no_impersonate && (f.is_script || f.is_executable)) {
                    f.severity = "HIGH";
                } else if (f.is_script || f.is_executable || f.no_impersonate) {
                    f.severity = "MEDIUM";
                } else {
                    f.severity = "INFO";
                }

                // Optionally dump inline/binary scripts for inspection
                if (!extract_scripts_dir.empty() && f.is_script) {
                    std::string cerr;
                    if (create_directories_long(extract_scripts_dir, cerr)) {
                        std::string ext = (base_type == 5 || base_type == 21 || base_type == 37 || base_type == 53)
                                              ? ".js" : ".vbs";
                        char sep =
#ifdef _WIN32
                            '\\';
#else
                            '/';
#endif
                        std::string base_dir = extract_scripts_dir;
                        while (!base_dir.empty() && (base_dir.back() == '/' || base_dir.back() == '\\')) base_dir.pop_back();
                        std::string out_path = base_dir + sep + MsiExtractor::sanitize_binary_stream_name(f.action) + ext;
                        if (base_type == 37 || base_type == 38) {
                            if (write_file_long(out_path, reinterpret_cast<const uint8_t*>(f.target.data()),
                                                f.target.size(), 0, 0, 0, cerr)) {
                                rep.extracted_scripts.push_back(out_path);
                            }
                        } else if ((base_type == 5 || base_type == 6) && !f.source.empty()) {
                            std::vector<uint8_t> sdata;
                            if (db.read_table_stream("Binary", f.source, sdata, cerr) &&
                                write_file_long(out_path, sdata.data(), sdata.size(), 0, 0, 0, cerr)) {
                                rep.extracted_scripts.push_back(out_path);
                            }
                        }
                    }
                }

                rep.custom_actions.push_back(std::move(f));
            }
            rep.custom_action_count = static_cast<int>(rep.custom_actions.size());
        }
    }
    return rep;
}

std::string AuditReport::to_text() const {
    std::ostringstream o;
    o << "=== LessMSI Security & CustomAction Audit ===\n"
      << "Package:           " << package_path << "\n"
      << "Version:           " << (package_version.empty() ? "(none)" : package_version) << "\n"
      << "Digital Signature: " << (has_digital_signature ? "Present" : "None")
      << " (Certs: " << digital_cert_count << ")\n"
      << "MsiFileHash rows:  " << file_hash_count << "\n"
      << "Directory Graph:   " << (directory_graph_valid ? "OK" : ("INVALID — " + directory_graph_error)) << "\n"
      << "CustomActions:     " << custom_action_count
      << " (NoImpersonate/SYSTEM: " << elevated_action_count
      << ", Scripts: " << script_action_count << ")\n";

    if (!custom_actions.empty()) {
        o << "\nCustomAction Findings:\n";
        for (const auto& f : custom_actions) {
            o << "  [" << f.severity << "] " << f.action
              << " (Type=" << f.type << ": " << f.kind_desc;
            for (const auto& fl : f.flags) o << ", " << fl;
            o << ")";
            if (!f.source.empty()) o << " Source=" << f.source;
            if (!f.target.empty()) {
                std::string t = f.target.size() > 80 ? (f.target.substr(0, 77) + "...") : f.target;
                o << " Target=" << escape_control_chars(t);
            }
            o << "\n";
        }
    }
    if (!extracted_scripts.empty()) {
        o << "\nExtracted Scripts (" << extracted_scripts.size() << "):\n";
        for (const auto& p : extracted_scripts) o << "  - " << p << "\n";
    }
    return o.str();
}

std::string AuditReport::to_json() const {
    std::ostringstream o;
    o << "{\n"
      << "  \"package\": " << json_quote(package_path) << ",\n"
      << "  \"version\": " << json_quote(package_version) << ",\n"
      << "  \"has_digital_signature\": " << (has_digital_signature ? "true" : "false") << ",\n"
      << "  \"digital_cert_count\": " << digital_cert_count << ",\n"
      << "  \"file_hash_count\": " << file_hash_count << ",\n"
      << "  \"directory_graph_valid\": " << (directory_graph_valid ? "true" : "false") << ",\n"
      << "  \"directory_graph_error\": " << json_quote(directory_graph_error) << ",\n"
      << "  \"custom_action_count\": " << custom_action_count << ",\n"
      << "  \"elevated_action_count\": " << elevated_action_count << ",\n"
      << "  \"script_action_count\": " << script_action_count << ",\n"
      << "  \"custom_actions\": [\n";
    for (size_t i = 0; i < custom_actions.size(); ++i) {
        const auto& f = custom_actions[i];
        if (i > 0) o << ",\n";
        o << "    {\"action\": " << json_quote(f.action)
          << ", \"type\": " << f.type
          << ", \"kind\": " << json_quote(f.kind_desc)
          << ", \"severity\": " << json_quote(f.severity)
          << ", \"no_impersonate\": " << (f.no_impersonate ? "true" : "false")
          << ", \"is_script\": " << (f.is_script ? "true" : "false")
          << ", \"source\": " << json_quote(f.source)
          << ", \"target\": " << json_quote(f.target) << "}";
    }
    o << "\n  ]\n}\n";
    return o.str();
}

// ============================================================================
// 4. MSI Diff (lessmsi diff a.msi b.msi)
// ============================================================================

DiffReport MsiInspector::diff(const MsiDatabase& db_a, const MsiDatabase& db_b, bool hash_files) {
    DiffReport dr;
    dr.path_a = db_a.path();
    dr.path_b = db_b.path();

    auto diff_kv_map = [](const std::map<std::string, std::string>& a,
                          const std::map<std::string, std::string>& b,
                          std::vector<DiffEntry>& out) {
        for (const auto& kv : a) {
            auto it = b.find(kv.first);
            if (it == b.end()) {
                out.push_back({"removed", kv.first, kv.second, ""});
            } else if (it->second != kv.second) {
                out.push_back({"changed", kv.first, kv.second, it->second});
            }
        }
        for (const auto& kv : b) {
            if (a.find(kv.first) == a.end()) {
                out.push_back({"added", kv.first, "", kv.second});
            }
        }
    };

    // 1. Files
    auto load_file_map = [&](const MsiDatabase& db) {
        std::map<std::string, std::string> m;
        std::unordered_map<std::string, std::string> hashes;
        if (hash_files) {
            auto vr = MsiExtractor::verify_integrity(db, 0);
            for (const auto& vf : vr.files) hashes[vf.file_key] = vf.sha256;
        }
        std::vector<MsiFileEntry> files;
        std::string err;
        if (MsiExtractor::load_files(db, files, err)) {
            for (const auto& f : files) {
                std::string k = f.relative_dir.empty() ? f.long_name : (f.relative_dir + "/" + f.long_name);
                std::string desc = "size=" + std::to_string(f.file_size);
                if (!f.version.empty()) desc += " ver=" + f.version;
                auto hit = hashes.find(f.file_key);
                if (hit != hashes.end()) desc += " sha256=" + hit->second.substr(0, 12);
                m[k] = desc;
            }
        }
        return m;
    };
    diff_kv_map(load_file_map(db_a), load_file_map(db_b), dr.files);

    // 2. Properties
    auto load_props = [](const MsiDatabase& db) {
        std::map<std::string, std::string> m;
        MsiTable t; std::string err;
        if (db.table_exists("Property") && db.read_table("Property", t, err)) {
            int cp = t.column_index("Property"), cv = t.column_index("Value");
            if (cp >= 0 && cv >= 0) {
                for (const auto& r : t.rows) m[r[cp].as_string()] = r[cv].as_string();
            }
        }
        return m;
    };
    diff_kv_map(load_props(db_a), load_props(db_b), dr.properties);

    // 3. Registry
    auto load_reg = [](const MsiDatabase& db) {
        std::map<std::string, std::string> m;
        MsiTable t; std::string err;
        if (db.table_exists("Registry") && db.read_table("Registry", t, err)) {
            int cr = t.column_index("Root"), ck = t.column_index("Key"),
                cn = t.column_index("Name"), cv = t.column_index("Value");
            if (cr >= 0 && ck >= 0) {
                for (const auto& r : t.rows) {
                    std::string k = root_num_to_hive(r[cr].as_int()) + "\\" + r[ck].as_string() +
                                    "\\" + (cn >= 0 ? r[cn].as_string() : "");
                    m[k] = (cv >= 0) ? r[cv].as_string() : "";
                }
            }
        }
        return m;
    };
    diff_kv_map(load_reg(db_a), load_reg(db_b), dr.registry);

    // 4. CustomAction
    auto load_ca = [](const MsiDatabase& db) {
        std::map<std::string, std::string> m;
        MsiTable t; std::string err;
        if (db.table_exists("CustomAction") && db.read_table("CustomAction", t, err)) {
            int ca = t.column_index("Action"), ct = t.column_index("Type"),
                cs = t.column_index("Source"), cg = t.column_index("Target");
            if (ca >= 0) {
                for (const auto& r : t.rows) {
                    std::string v = "type=" + (ct >= 0 ? r[ct].as_string() : "") +
                                    " src=" + (cs >= 0 ? r[cs].as_string() : "") +
                                    " tgt=" + (cg >= 0 ? r[cg].as_string() : "");
                    m[r[ca].as_string()] = v;
                }
            }
        }
        return m;
    };
    diff_kv_map(load_ca(db_a), load_ca(db_b), dr.custom_actions);

    return dr;
}

std::string DiffReport::to_text() const {
    std::ostringstream o;
    o << "=== LessMSI Package Diff ===\n"
      << "A: " << path_a << "\n"
      << "B: " << path_b << "\n";

    auto print_sec = [&](const std::string& title, const std::vector<DiffEntry>& items) {
        o << "\n" << title << " (" << items.size() << " difference(s)):\n";
        for (const auto& d : items) {
            if (d.kind == "added")        o << "  + " << d.key << "  [" << d.new_val << "]\n";
            else if (d.kind == "removed") o << "  - " << d.key << "  [" << d.old_val << "]\n";
            else                          o << "  ~ " << d.key << "  [" << d.old_val << " -> " << d.new_val << "]\n";
        }
    };
    print_sec("Files", files);
    print_sec("Properties", properties);
    print_sec("Registry", registry);
    print_sec("CustomActions", custom_actions);
    return o.str();
}

std::string DiffReport::to_json() const {
    auto emit_arr = [](std::ostringstream& o, const std::vector<DiffEntry>& items) {
        o << "[";
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) o << ", ";
            o << "{\"kind\": " << json_quote(items[i].kind)
              << ", \"key\": " << json_quote(items[i].key)
              << ", \"old\": " << json_quote(items[i].old_val)
              << ", \"new\": " << json_quote(items[i].new_val) << "}";
        }
        o << "]";
    };
    std::ostringstream o;
    o << "{\n  \"a\": " << json_quote(path_a) << ",\n  \"b\": " << json_quote(path_b) << ",\n  \"files\": ";
    emit_arr(o, files);
    o << ",\n  \"properties\": ";
    emit_arr(o, properties);
    o << ",\n  \"registry\": ";
    emit_arr(o, registry);
    o << ",\n  \"custom_actions\": ";
    emit_arr(o, custom_actions);
    o << "\n}\n";
    return o.str();
}

// ============================================================================
// 5. Transform (.mst / .msp embedded transforms) Parser
// ============================================================================

TransformReport MsiInspector::inspect_transforms(const MsiDatabase& db) {
    TransformReport rep;
    rep.package_path = db.path();
    const auto& cfbf = db.storage();

    auto parse_storage_as_transform = [&](int32_t storage_id, const std::string& storage_name) {
        TransformInfo ti;
        ti.name = storage_name;
        auto children = cfbf.list_children_of(storage_id);
        const CfbfEntry* pool_e = nullptr;
        const CfbfEntry* data_e = nullptr;

        for (const auto* ch : children) {
            if (ch->object_type != 2) continue;
            if (ch->is_table) {
                if (ch->decoded_name == "_StringPool") pool_e = ch;
                else if (ch->decoded_name == "_StringData") data_e = ch;
                else ti.modified_tables.push_back(ch->decoded_name);
            } else {
                std::vector<uint8_t> buf;
                std::string serr;
                if (cfbf.read_stream(*ch, buf, serr) && CabArchive::has_folders(buf.data(), buf.size())) {
                    ti.cab_streams.push_back(ch->decoded_name);
                }
            }
        }
        std::sort(ti.modified_tables.begin(), ti.modified_tables.end());

        // Decode transform string pool additions
        if (pool_e && data_e) {
            std::vector<uint8_t> pb, dbuf;
            std::string serr;
            if (cfbf.read_stream(*pool_e, pb, serr) && cfbf.read_stream(*data_e, dbuf, serr) && pb.size() >= 4) {
                uint16_t cp = rd16_le(pb.data());
                size_t dp = 0, pp = 4;
                while (pp + 4 <= pb.size()) {
                    uint16_t len_lo = rd16_le(pb.data() + pp);
                    uint16_t refcnt = rd16_le(pb.data() + pp + 2);
                    pp += 4;
                    uint32_t slen = len_lo;
                    if (len_lo == 0 && refcnt != 0) {
                        if (pp + 4 > pb.size()) break;
                        slen = rd32_le(pb.data() + pp);
                        pp += 4;
                    }
                    if (slen > 0 && dp < dbuf.size()) {
                        uint32_t take = static_cast<uint32_t>(std::min<size_t>(slen, dbuf.size() - dp));
                        std::string s = codepage_to_utf8(dbuf.data() + dp, take, cp);
                        if (!s.empty()) ti.added_strings.push_back(std::move(s));
                        dp += take;
                    }
                }
            }
        }
        rep.transforms.push_back(std::move(ti));
    };

    auto substorages = cfbf.list_substorages();
    if (!substorages.empty()) {
        // .msp patch containing embedded .mst transform substorages!
        for (const auto* stg : substorages) {
            parse_storage_as_transform(static_cast<int32_t>(stg->id), stg->decoded_name);
        }
    } else {
        // Standalone .mst transform file at root storage (id 0)
        parse_storage_as_transform(0, "(root)");
        std::string serr;
        if (!rep.transforms.empty()) {
            cfbf.read_summary_info(rep.transforms[0].summary, serr);
        }
    }
    return rep;
}

std::string TransformReport::to_text() const {
    std::ostringstream o;
    o << "=== LessMSI Transform (.mst/.msp) Inspection ===\n"
      << "Package: " << package_path << "\n"
      << "Transforms found: " << transforms.size() << "\n";
    for (const auto& t : transforms) {
        o << "\nTransform: " << t.name << "\n"
          << "  Modified tables (" << t.modified_tables.size() << "): ";
        for (size_t i = 0; i < t.modified_tables.size(); ++i) {
            if (i > 0) o << ", ";
            o << t.modified_tables[i];
        }
        o << "\n  String pool entries: " << t.added_strings.size() << "\n";
        if (!t.cab_streams.empty()) {
            o << "  Embedded CABs: ";
            for (size_t i = 0; i < t.cab_streams.size(); ++i) {
                if (i > 0) o << ", ";
                o << t.cab_streams[i];
            }
            o << "\n";
        }
    }
    return o.str();
}

std::string TransformReport::to_json() const {
    std::ostringstream o;
    o << "{\n  \"package\": " << json_quote(package_path) << ",\n  \"transforms\": [\n";
    for (size_t i = 0; i < transforms.size(); ++i) {
        const auto& t = transforms[i];
        if (i > 0) o << ",\n";
        o << "    {\"name\": " << json_quote(t.name) << ", \"modified_tables\": [";
        for (size_t j = 0; j < t.modified_tables.size(); ++j) {
            if (j > 0) o << ", ";
            o << json_quote(t.modified_tables[j]);
        }
        o << "], \"string_count\": " << t.added_strings.size() << "}";
    }
    o << "\n  ]\n}\n";
    return o.str();
}

// ============================================================================
// 6. Formatters for ls, summary, and verify
// ============================================================================

std::string MsiInspector::format_file_list(const std::vector<MsiFileEntry>& files, bool as_json) {
    std::ostringstream o;
    if (as_json) {
        o << "[\n";
        for (size_t i = 0; i < files.size(); ++i) {
            const auto& f = files[i];
            if (i > 0) o << ",\n";
            std::string path = f.relative_dir.empty() ? f.long_name : (f.relative_dir + "/" + f.long_name);
            o << "  {\"path\": " << json_quote(path)
              << ", \"name\": " << json_quote(f.long_name)
              << ", \"directory\": " << json_quote(f.relative_dir)
              << ", \"size\": " << f.file_size
              << ", \"version\": " << json_quote(f.version)
              << ", \"file_key\": " << json_quote(f.file_key)
              << ", \"component\": " << json_quote(f.component) << "}";
        }
        o << "\n]\n";
        return o.str();
    }
    o << std::left << std::setw(12) << "Size" << std::setw(18) << "Version" << "Path\n"
      << std::string(70, '-') << "\n";
    uint64_t total_bytes = 0;
    for (const auto& f : files) {
        std::string path = f.relative_dir.empty() ? f.long_name : (f.relative_dir + "/" + f.long_name);
        o << std::right << std::setw(10) << f.file_size << "  "
          << std::left << std::setw(18) << (f.version.empty() ? "-" : f.version)
          << path << "\n";
        if (f.file_size > 0) total_bytes += static_cast<uint64_t>(f.file_size);
    }
    o << std::string(70, '-') << "\n"
      << files.size() << " file(s), " << total_bytes << " bytes total.\n";
    return o.str();
}

std::string MsiInspector::format_summary_json(const SummaryInfo& info, const std::string& version) {
    std::ostringstream o;
    o << "{\n  \"version\": " << json_quote(version) << ",\n  \"properties\": {\n";
    bool first = true;
    for (const auto& kv : info.all_properties) {
        if (!first) o << ",\n";
        o << "    " << json_quote(kv.first) << ": " << json_quote(kv.second);
        first = false;
    }
    o << "\n  }\n}\n";
    return o.str();
}

std::string MsiInspector::format_verify_result(const VerifyResult& vr, bool as_json) {
    std::ostringstream o;
    if (as_json) {
        o << "{\n"
          << "  \"success\": " << (vr.success ? "true" : "false") << ",\n"
          << "  \"files_checked\": " << vr.files_checked << ",\n"
          << "  \"files_failed\": " << vr.files_failed << ",\n"
          << "  \"msi_hash_verified\": " << vr.msi_hash_verified << ",\n"
          << "  \"files\": [\n";
        for (size_t i = 0; i < vr.files.size(); ++i) {
            const auto& f = vr.files[i];
            if (i > 0) o << ",\n";
            o << "    {\"file_key\": " << json_quote(f.file_key)
              << ", \"name\": " << json_quote(f.long_name)
              << ", \"size\": " << f.actual_size
              << ", \"size_ok\": " << (f.size_ok ? "true" : "false")
              << ", \"sha256\": " << json_quote(f.sha256)
              << ", \"md5\": " << json_quote(f.md5)
              << ", \"md5_verified\": " << (f.md5_checked && f.md5_ok ? "true" : "false") << "}";
        }
        o << "\n  ]\n}\n";
        return o.str();
    }
    o << "Verified " << vr.files_checked << " file(s): "
      << (vr.success ? "OK" : "FAILED")
      << " (failed=" << vr.files_failed << ", MsiFileHash verified=" << vr.msi_hash_verified << ")\n";
    for (const auto& e : vr.errors) o << "  ERROR: " << e << "\n";
    return o.str();
}

} // namespace lessmsi
