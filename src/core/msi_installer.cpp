#include <lessmsi/msi_installer.hpp>
#include <lessmsi/cab_reader.hpp>
#include <lessmsi/hash_json.hpp>
#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#endif

namespace lessmsi {

namespace {

std::string now_utc_iso() {
    std::time_t t = std::time(nullptr);
    std::tm g{};
#ifdef _WIN32
    gmtime_s(&g, &t);
#else
    gmtime_r(&t, &g);
#endif
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  g.tm_year + 1900, g.tm_mon + 1, g.tm_mday,
                  g.tm_hour, g.tm_min, g.tm_sec);
    return buf;
}

std::string trim_ws(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string ensure_trailing_sep(const std::string& p) {
    if (p.empty()) return p;
    char back = p.back();
    if (back == '/' || back == '\\') return p;
#ifdef _WIN32
    return p + "\\";
#else
    return p + "/";
#endif
}

std::string strip_trailing_sep(const std::string& p) {
    std::string out = p;
    while (out.size() > 1 && (out.back() == '/' || out.back() == '\\')) {
        if (out.size() == 3 && out[1] == ':') break; // keep "C:\"
        out.pop_back();
    }
    return out;
}

std::string join_native_path(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    auto pa = fs_path_from_utf8(a);
    auto pb = fs_path_from_utf8(b);
    return utf8_from_fs_path(pa / pb);
}

std::string get_env_utf8(const std::string& name) {
#ifdef _WIN32
    std::wstring wn = utf8_to_wstring(name);
    DWORD sz = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (sz == 0) return {};
    std::wstring val(sz, L'\0');
    DWORD got = GetEnvironmentVariableW(wn.c_str(), val.data(), sz);
    val.resize(got);
    return wstring_to_utf8(val);
#else
    const char* v = std::getenv(name.c_str());
    return v ? std::string(v) : std::string();
#endif
}

std::string sanitize_guid_filename(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '{' || c == '}' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "unknown_product" : out;
}

std::string lookup_prop_ci(const std::map<std::string, std::string>& props, const std::string& name) {
    auto it = props.find(name);
    if (it != props.end()) return it->second;
    for (const auto& kv : props) {
        if (iequals_ascii(kv.first, name)) return kv.second;
    }
    return {};
}

// ============================================================================
// Recursive-Descent MSI Condition Evaluator
// ============================================================================

struct CondParser {
    const std::string& s;
    const std::map<std::string, std::string>& props;
    size_t pos = 0;

    void skip_ws() {
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
    }

    bool match_kw(const char* kw) {
        skip_ws();
        size_t len = std::strlen(kw);
        if (pos + len > s.size()) return false;
        for (size_t i = 0; i < len; ++i) {
            if (std::toupper(static_cast<unsigned char>(s[pos + i])) != std::toupper(static_cast<unsigned char>(kw[i]))) {
                return false;
            }
        }
        if (pos + len < s.size()) {
            unsigned char nxt = static_cast<unsigned char>(s[pos + len]);
            if (std::isalnum(nxt) || nxt == '_' || nxt == '.') return false;
        }
        pos += len;
        return true;
    }

    bool parse_or() {
        bool v = parse_and();
        while (true) {
            if (match_kw("OR")) {
                bool r = parse_and();
                v = v || r;
            } else if (match_kw("XOR")) {
                bool r = parse_and();
                v = (v != r);
            } else if (match_kw("IMP")) {
                bool r = parse_and();
                v = (!v) || r;
            } else if (match_kw("EQV")) {
                bool r = parse_and();
                v = (v == r);
            } else {
                break;
            }
        }
        return v;
    }

    bool parse_and() {
        bool v = parse_not();
        while (match_kw("AND")) {
            bool r = parse_not();
            v = v && r;
        }
        return v;
    }

    bool parse_not() {
        if (match_kw("NOT")) return !parse_not();
        return parse_comparison();
    }

    struct Atom {
        bool is_literal = false;
        bool is_int = false;
        int64_t ival = 0;
        std::string sval;
        bool truthy = false;
    };

    Atom parse_atom() {
        skip_ws();
        Atom a;
        if (pos >= s.size()) return a;
        if (s[pos] == '"') {
            ++pos;
            while (pos < s.size() && s[pos] != '"') a.sval.push_back(s[pos++]);
            if (pos < s.size() && s[pos] == '"') ++pos;
            a.is_literal = true;
            a.truthy = !a.sval.empty();
            return a;
        }
        // Number (optional leading -)
        if (std::isdigit(static_cast<unsigned char>(s[pos])) ||
            (s[pos] == '-' && pos + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[pos + 1])))) {
            size_t start = pos;
            if (s[pos] == '-') ++pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) ++pos;
            a.sval = s.substr(start, pos - start);
            a.ival = std::strtoll(a.sval.c_str(), nullptr, 10);
            a.is_literal = true;
            a.is_int = true;
            a.truthy = (a.ival != 0);
            return a;
        }
        // Property / Feature / Component / Env identifier
        size_t start = pos;
        if (s[pos] == '%' || s[pos] == '$' || s[pos] == '?' || s[pos] == '&' || s[pos] == '!') ++pos;
        while (pos < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[pos]);
            if (std::isalnum(c) || c == '_' || c == '.') ++pos;
            else break;
        }
        std::string id = s.substr(start, pos - start);
        if (id.empty()) return a;
        if (id[0] == '%') {
            a.sval = get_env_utf8(id.substr(1));
        } else if (id[0] == '$' || id[0] == '&' || id[0] == '?' || id[0] == '!') {
            // Component/feature action state: treat install action as 3 (INSTALLSTATE_LOCAL)
            a.sval = (id[0] == '$' || id[0] == '&') ? "3" : "-1";
            a.is_int = true;
            a.ival = (id[0] == '$' || id[0] == '&') ? 3 : -1;
            a.truthy = (a.ival > 0);
            return a;
        } else {
            a.sval = lookup_prop_ci(props, id);
        }
        a.truthy = !a.sval.empty();
        // Check if property value is purely numeric
        if (!a.sval.empty()) {
            char* endp = nullptr;
            long long iv = std::strtoll(a.sval.c_str(), &endp, 10);
            if (endp && *endp == '\0') {
                a.is_int = true;
                a.ival = iv;
            }
        }
        return a;
    }

    std::string parse_op() {
        skip_ws();
        if (pos >= s.size()) return {};
        static const char* kOps[] = {
            "~<>", "~<=", "~>=", "~><", "~<<", "~>>",
            "~=", "~<", "~>",
            "<>", "<=", ">=", "><", "<<", ">>",
            "=", "<", ">"
        };
        for (const char* op : kOps) {
            size_t len = std::strlen(op);
            if (pos + len <= s.size() && s.compare(pos, len, op) == 0) {
                pos += len;
                return op;
            }
        }
        return {};
    }

    bool parse_comparison() {
        skip_ws();
        if (pos < s.size() && s[pos] == '(') {
            ++pos;
            bool inner = parse_or();
            skip_ws();
            if (pos < s.size() && s[pos] == ')') ++pos;
            return inner;
        }
        Atom lhs = parse_atom();
        std::string op = parse_op();
        if (op.empty()) return lhs.truthy;
        Atom rhs = parse_atom();

        bool ci = (!op.empty() && op[0] == '~');
        std::string core = ci ? op.substr(1) : op;

        std::string ls = ci ? to_lower_ascii(lhs.sval) : lhs.sval;
        std::string rs = ci ? to_lower_ascii(rhs.sval) : rhs.sval;

        if (core == "><") return ls.find(rs) != std::string::npos;
        if (core == "<<") return ls.size() >= rs.size() && ls.compare(0, rs.size(), rs) == 0;
        if (core == ">>") return ls.size() >= rs.size() && ls.compare(ls.size() - rs.size(), rs.size(), rs) == 0;

        if (lhs.is_int && rhs.is_int) {
            if (core == "=")  return lhs.ival == rhs.ival;
            if (core == "<>") return lhs.ival != rhs.ival;
            if (core == "<")  return lhs.ival <  rhs.ival;
            if (core == "<=") return lhs.ival <= rhs.ival;
            if (core == ">")  return lhs.ival >  rhs.ival;
            if (core == ">=") return lhs.ival >= rhs.ival;
        }
        int cmp = ls.compare(rs);
        if (core == "=")  return cmp == 0;
        if (core == "<>") return cmp != 0;
        if (core == "<")  return cmp < 0;
        if (core == "<=") return cmp <= 0;
        if (core == ">")  return cmp > 0;
        if (core == ">=") return cmp >= 0;
        return false;
    }
};

// ============================================================================
// Standard Windows Folder Discovery
// ============================================================================

void populate_standard_properties(std::map<std::string, std::string>& props,
                                  const InstallOptions& options) {
    props["VersionNT"] = "603";
    props["VersionNT64"] = "603";
    props["WindowsBuild"] = "22631";
    props["MsiNTProductType"] = "1";
    props["ServicePackLevel"] = "0";
    props["Privileged"] = options.per_user ? "0" : "1";
    props["AdminUser"] = options.per_user ? "0" : "1";
    props["ALLUSERS"] = options.per_user ? "" : "1";
    props["UILevel"] = options.quiet ? "2" : "5";
    props["VersionMsi"] = "5.00";
    props["Intel"] = "6";
    props["Intel64"] = "6";
    props["Msix64"] = "6";

#ifdef _WIN32
    auto get_csidl = [](int csidl) -> std::string {
        wchar_t buf[MAX_PATH * 2]{};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, buf))) {
            return ensure_trailing_sep(wstring_to_utf8(buf));
        }
        return {};
    };
    std::string pf64 = get_env_utf8("ProgramW6432");
    if (pf64.empty()) pf64 = get_csidl(CSIDL_PROGRAM_FILES);
    else pf64 = ensure_trailing_sep(pf64);
    std::string pf32 = get_env_utf8("ProgramFiles(x86)");
    if (pf32.empty()) pf32 = pf64;
    else pf32 = ensure_trailing_sep(pf32);

    std::string cf64 = get_env_utf8("CommonProgramW6432");
    if (cf64.empty()) cf64 = get_csidl(CSIDL_PROGRAM_FILES_COMMON);
    else cf64 = ensure_trailing_sep(cf64);
    std::string cf32 = get_env_utf8("CommonProgramFiles(x86)");
    if (cf32.empty()) cf32 = cf64;
    else cf32 = ensure_trailing_sep(cf32);

    std::string local_app = get_csidl(CSIDL_LOCAL_APPDATA);
    std::string roam_app  = get_csidl(CSIDL_APPDATA);
    std::string comm_app  = get_csidl(CSIDL_COMMON_APPDATA);
    std::string sys_dir   = get_csidl(CSIDL_SYSTEM);
    std::string win_dir   = get_csidl(CSIDL_WINDOWS);
    std::string desk      = get_csidl(options.per_user ? CSIDL_DESKTOPDIRECTORY : CSIDL_COMMON_DESKTOPDIRECTORY);
    if (desk.empty()) desk = get_csidl(CSIDL_DESKTOPDIRECTORY);
    std::string pmenu     = get_csidl(options.per_user ? CSIDL_PROGRAMS : CSIDL_COMMON_PROGRAMS);
    if (pmenu.empty()) pmenu = get_csidl(CSIDL_PROGRAMS);
    std::string smenu     = get_csidl(options.per_user ? CSIDL_STARTMENU : CSIDL_COMMON_STARTMENU);
    std::string startup   = get_csidl(options.per_user ? CSIDL_STARTUP : CSIDL_COMMON_STARTUP);
    std::string personal  = get_csidl(CSIDL_PERSONAL);
    wchar_t tbuf[MAX_PATH * 2]{};
    GetTempPathW(MAX_PATH * 2, tbuf);
    std::string temp_dir  = ensure_trailing_sep(wstring_to_utf8(tbuf));

    if (options.per_user) {
        std::string user_progs = ensure_trailing_sep(join_native_path(local_app, "Programs"));
        pf64 = user_progs;
        pf32 = user_progs;
        cf64 = ensure_trailing_sep(join_native_path(user_progs, "Common"));
        cf32 = cf64;
        comm_app = local_app;
    }

    if (options.portable_install && !options.portable_root.empty()) {
        std::string r = ensure_trailing_sep(options.portable_root);
        props["TARGETDIR"]           = r;
        props["WindowsVolume"]       = r;
        props["ProgramFilesFolder"]  = ensure_trailing_sep(join_native_path(r, "Program Files"));
        props["ProgramFiles64Folder"]= ensure_trailing_sep(join_native_path(r, "Program Files"));
        props["CommonFilesFolder"]   = ensure_trailing_sep(join_native_path(r, "Common Files"));
        props["CommonFiles64Folder"] = ensure_trailing_sep(join_native_path(r, "Common Files"));
        props["SystemFolder"]        = ensure_trailing_sep(join_native_path(r, "System32"));
        props["System64Folder"]      = ensure_trailing_sep(join_native_path(r, "System32"));
        props["WindowsFolder"]       = ensure_trailing_sep(join_native_path(r, "Windows"));
        props["AppDataFolder"]       = ensure_trailing_sep(join_native_path(r, "AppData"));
        props["LocalAppDataFolder"]  = ensure_trailing_sep(join_native_path(r, "LocalAppData"));
        props["CommonAppDataFolder"] = ensure_trailing_sep(join_native_path(r, "ProgramData"));
        props["DesktopFolder"]       = ensure_trailing_sep(join_native_path(r, "Desktop"));
        props["ProgramMenuFolder"]   = ensure_trailing_sep(join_native_path(r, "StartMenu\\Programs"));
        props["StartMenuFolder"]     = ensure_trailing_sep(join_native_path(r, "StartMenu"));
        props["StartupFolder"]       = ensure_trailing_sep(join_native_path(r, "StartMenu\\Startup"));
        props["PersonalFolder"]      = ensure_trailing_sep(join_native_path(r, "Documents"));
        props["TempFolder"]          = ensure_trailing_sep(join_native_path(r, "Temp"));
    } else {
        std::string sys_drive = get_env_utf8("SystemDrive");
        if (sys_drive.empty()) sys_drive = "C:";
        props["TARGETDIR"]           = ensure_trailing_sep(sys_drive);
        props["WindowsVolume"]       = ensure_trailing_sep(sys_drive);
        props["ProgramFilesFolder"]  = pf32;
        props["ProgramFiles64Folder"]= pf64;
        props["CommonFilesFolder"]   = cf32;
        props["CommonFiles64Folder"] = cf64;
        props["SystemFolder"]        = sys_dir;
        props["System64Folder"]      = sys_dir;
        props["WindowsFolder"]       = win_dir;
        props["AppDataFolder"]       = roam_app;
        props["LocalAppDataFolder"]  = local_app;
        props["CommonAppDataFolder"] = comm_app;
        props["DesktopFolder"]       = desk;
        props["ProgramMenuFolder"]   = pmenu;
        props["StartMenuFolder"]     = smenu;
        props["StartupFolder"]       = startup;
        props["PersonalFolder"]      = personal;
        props["TempFolder"]          = temp_dir;
    }
#else
    std::string root = options.portable_root;
    if (root.empty()) {
        auto it = options.properties.find("TARGETDIR");
        if (it != options.properties.end() && !it->second.empty()) root = it->second;
    }
    if (root.empty()) root = utf8_from_fs_path(std::filesystem::temp_directory_path() / "lessmsi_install");
    root = ensure_trailing_sep(root);
    props["TARGETDIR"]           = root;
    props["WindowsVolume"]       = root;
    props["ProgramFilesFolder"]  = ensure_trailing_sep(join_native_path(root, "Program Files"));
    props["ProgramFiles64Folder"]= ensure_trailing_sep(join_native_path(root, "Program Files"));
    props["CommonFilesFolder"]   = ensure_trailing_sep(join_native_path(root, "Common Files"));
    props["CommonFiles64Folder"] = ensure_trailing_sep(join_native_path(root, "Common Files"));
    props["SystemFolder"]        = ensure_trailing_sep(join_native_path(root, "System32"));
    props["System64Folder"]      = ensure_trailing_sep(join_native_path(root, "System32"));
    props["WindowsFolder"]       = ensure_trailing_sep(join_native_path(root, "Windows"));
    props["AppDataFolder"]       = ensure_trailing_sep(join_native_path(root, "AppData"));
    props["LocalAppDataFolder"]  = ensure_trailing_sep(join_native_path(root, "LocalAppData"));
    props["CommonAppDataFolder"] = ensure_trailing_sep(join_native_path(root, "ProgramData"));
    props["DesktopFolder"]       = ensure_trailing_sep(join_native_path(root, "Desktop"));
    props["ProgramMenuFolder"]   = ensure_trailing_sep(join_native_path(root, "StartMenu/Programs"));
    props["StartMenuFolder"]     = ensure_trailing_sep(join_native_path(root, "StartMenu"));
    props["StartupFolder"]       = ensure_trailing_sep(join_native_path(root, "StartMenu/Startup"));
    props["PersonalFolder"]      = ensure_trailing_sep(join_native_path(root, "Documents"));
    props["TempFolder"]          = ensure_trailing_sep(join_native_path(root, "Temp"));
#endif
}

// ============================================================================
// Directory Table Resolution (real target paths honoring overrides)
// ============================================================================

struct DirNode {
    std::string id;
    std::string parent;
    std::string target_name;
};

std::string resolve_dir_target(const std::string& id,
                               const std::unordered_map<std::string, DirNode>& nodes,
                               std::map<std::string, std::string>& resolved_cache,
                               const std::map<std::string, std::string>& props,
                               std::unordered_set<std::string>& visiting,
                               std::string& error) {
    auto cit = resolved_cache.find(id);
    if (cit != resolved_cache.end()) return cit->second;

    // If a property explicitly defines this directory ID (e.g. ProgramFilesFolder, TARGETDIR, INSTALLDIR), use it!
    auto pit = props.find(id);
    if (pit != props.end() && !pit->second.empty()) {
        std::string val = ensure_trailing_sep(pit->second);
        resolved_cache[id] = val;
        return val;
    }

    auto nit = nodes.find(id);
    if (nit == nodes.end()) {
        std::string fallback = ensure_trailing_sep(lookup_prop_ci(props, "TARGETDIR"));
        resolved_cache[id] = fallback;
        return fallback;
    }

    if (!visiting.insert(id).second) {
        error = "Directory table cycle detected at '" + id + "'.";
        return {};
    }

    const DirNode& n = nit->second;
    std::string base;
    if (n.parent.empty() || n.parent == n.id) {
        base = ensure_trailing_sep(lookup_prop_ci(props, "TARGETDIR"));
    } else {
        base = resolve_dir_target(n.parent, nodes, resolved_cache, props, visiting, error);
        if (!error.empty()) {
            visiting.erase(id);
            return {};
        }
    }
    visiting.erase(id);

    std::string out = base;
    if (!n.target_name.empty() && n.target_name != "." && !iequals_ascii(n.target_name, "SourceDir")) {
        if (!MsiExtractor::validate_path_component(n.target_name, error)) {
            return {};
        }
        out = ensure_trailing_sep(join_native_path(strip_trailing_sep(base), n.target_name));
    }
    resolved_cache[id] = out;
    return out;
}

// ============================================================================
// Simple JSON Receipt Serializer / Parser (zero external dependencies)
// ============================================================================

std::string json_unescape_str(const std::string& s, size_t& pos) {
    std::string out;
    if (pos >= s.size() || s[pos] != '"') return out;
    ++pos;
    while (pos < s.size() && s[pos] != '"') {
        if (s[pos] == '\\' && pos + 1 < s.size()) {
            char c = s[++pos];
            if (c == 'n') out.push_back('\n');
            else if (c == 'r') out.push_back('\r');
            else if (c == 't') out.push_back('\t');
            else out.push_back(c);
            ++pos;
        } else {
            out.push_back(s[pos++]);
        }
    }
    if (pos < s.size() && s[pos] == '"') ++pos;
    return out;
}

bool extract_json_string_field(const std::string& js, const std::string& key, std::string& out) {
    std::string needle = "\"" + key + "\"";
    size_t p = js.find(needle);
    if (p == std::string::npos) return false;
    p = js.find(':', p + needle.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < js.size() && std::isspace(static_cast<unsigned char>(js[p]))) ++p;
    if (p >= js.size() || js[p] != '"') return false;
    out = json_unescape_str(js, p);
    return true;
}

bool extract_json_bool_field(const std::string& js, const std::string& key, bool def_val = false) {
    std::string needle = "\"" + key + "\"";
    size_t p = js.find(needle);
    if (p == std::string::npos) return def_val;
    p = js.find(':', p + needle.size());
    if (p == std::string::npos) return def_val;
    ++p;
    while (p < js.size() && std::isspace(static_cast<unsigned char>(js[p]))) ++p;
    return js.compare(p, 4, "true") == 0;
}

std::vector<std::string> extract_json_string_array(const std::string& js, const std::string& key) {
    std::vector<std::string> res;
    std::string needle = "\"" + key + "\"";
    size_t p = js.find(needle);
    if (p == std::string::npos) return res;
    p = js.find('[', p + needle.size());
    if (p == std::string::npos) return res;
    ++p;
    while (p < js.size()) {
        while (p < js.size() && (std::isspace(static_cast<unsigned char>(js[p])) || js[p] == ',')) ++p;
        if (p >= js.size() || js[p] == ']') break;
        if (js[p] == '"') res.push_back(json_unescape_str(js, p));
        else break;
    }
    return res;
}

// ============================================================================
// Windows Registry / Shortcut / Env / CustomAction Helpers
// ============================================================================

#ifdef _WIN32
HKEY hkey_from_name(const std::string& root) {
    if (root == "HKLM") return HKEY_LOCAL_MACHINE;
    if (root == "HKCU") return HKEY_CURRENT_USER;
    if (root == "HKCR") return HKEY_CLASSES_ROOT;
    if (root == "HKU")  return HKEY_USERS;
    return HKEY_CURRENT_USER;
}

bool write_windows_registry_entry(const std::string& root_name,
                                  const std::string& key_path,
                                  const std::string& val_name,
                                  const std::string& raw_val,
                                  bool& created_key_out,
                                  std::string& err) {
    HKEY root = hkey_from_name(root_name);
    std::wstring wkey = utf8_to_wstring(key_path);
    HKEY hk = nullptr;
    DWORD disp = 0;
    LONG rc = RegCreateKeyExW(root, wkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, &disp);
    if (rc != ERROR_SUCCESS) {
        err = "RegCreateKeyExW failed (" + std::to_string(rc) + ") for " + root_name + "\\" + key_path;
        return false;
    }
    created_key_out = (disp == REG_CREATED_NEW_KEY);

    // Sentinel rows ("+", "-", "*") only ensure key creation or deletion on uninstall
    if (val_name == "+" || val_name == "-" || val_name == "*") {
        RegCloseKey(hk);
        return true;
    }

    std::wstring wname = utf8_to_wstring(val_name);
    const wchar_t* vname_ptr = wname.empty() ? nullptr : wname.c_str();

    if (raw_val.size() >= 2 && raw_val[0] == '#' && (raw_val[1] == 'x' || raw_val[1] == 'X')) {
        // REG_BINARY hex string
        std::vector<uint8_t> bin;
        for (size_t i = 2; i + 1 < raw_val.size(); i += 2) {
            char hx[3] = {raw_val[i], raw_val[i + 1], 0};
            bin.push_back(static_cast<uint8_t>(std::strtoul(hx, nullptr, 16)));
        }
        rc = RegSetValueExW(hk, vname_ptr, 0, REG_BINARY,
                            bin.empty() ? nullptr : bin.data(), static_cast<DWORD>(bin.size()));
    } else if (raw_val.size() >= 2 && raw_val[0] == '#' && raw_val[1] == '%') {
        std::wstring ws = utf8_to_wstring(raw_val.substr(2));
        rc = RegSetValueExW(hk, vname_ptr, 0, REG_EXPAND_SZ,
                            reinterpret_cast<const BYTE*>(ws.c_str()),
                            static_cast<DWORD>((ws.size() + 1) * sizeof(wchar_t)));
    } else if (raw_val.size() >= 2 && raw_val[0] == '#' && raw_val[1] == '#') {
        std::wstring ws = utf8_to_wstring(raw_val.substr(1));
        rc = RegSetValueExW(hk, vname_ptr, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(ws.c_str()),
                            static_cast<DWORD>((ws.size() + 1) * sizeof(wchar_t)));
    } else if (raw_val.size() >= 2 && raw_val[0] == '#' &&
               (std::isdigit(static_cast<unsigned char>(raw_val[1])) || raw_val[1] == '-')) {
        DWORD dw = static_cast<DWORD>(std::strtoll(raw_val.c_str() + 1, nullptr, 10));
        rc = RegSetValueExW(hk, vname_ptr, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&dw), sizeof(dw));
    } else if (raw_val.find('\0') != std::string::npos) {
        // REG_MULTI_SZ (embedded NULs from [~])
        std::wstring wmulti;
        size_t pos = 0;
        while (pos <= raw_val.size()) {
            size_t nul = raw_val.find('\0', pos);
            std::string part = (nul == std::string::npos) ? raw_val.substr(pos) : raw_val.substr(pos, nul - pos);
            if (!part.empty()) {
                wmulti += utf8_to_wstring(part);
                wmulti.push_back(L'\0');
            }
            if (nul == std::string::npos) break;
            pos = nul + 1;
        }
        wmulti.push_back(L'\0');
        rc = RegSetValueExW(hk, vname_ptr, 0, REG_MULTI_SZ,
                            reinterpret_cast<const BYTE*>(wmulti.c_str()),
                            static_cast<DWORD>(wmulti.size() * sizeof(wchar_t)));
    } else {
        std::wstring ws = utf8_to_wstring(raw_val);
        rc = RegSetValueExW(hk, vname_ptr, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(ws.c_str()),
                            static_cast<DWORD>((ws.size() + 1) * sizeof(wchar_t)));
    }

    RegCloseKey(hk);
    if (rc != ERROR_SUCCESS) {
        err = "RegSetValueExW failed (" + std::to_string(rc) + ") for " + root_name + "\\" + key_path;
        return false;
    }
    return true;
}

bool create_windows_shortcut(const std::string& lnk_path,
                             const std::string& target_path,
                             const std::string& arguments,
                             const std::string& work_dir,
                             const std::string& description,
                             const std::string& icon_path,
                             int icon_idx) {
    HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW* psl = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&psl));
    bool ok = false;
    if (SUCCEEDED(hr) && psl) {
        psl->SetPath(utf8_to_wstring(target_path).c_str());
        if (!arguments.empty()) psl->SetArguments(utf8_to_wstring(arguments).c_str());
        if (!work_dir.empty()) psl->SetWorkingDirectory(utf8_to_wstring(work_dir).c_str());
        if (!description.empty()) psl->SetDescription(utf8_to_wstring(description).c_str());
        if (!icon_path.empty()) psl->SetIconLocation(utf8_to_wstring(icon_path).c_str(), icon_idx);

        IPersistFile* ppf = nullptr;
        if (SUCCEEDED(psl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&ppf))) && ppf) {
            std::wstring wlnk = utf8_to_wstring(lnk_path);
            ok = SUCCEEDED(ppf->Save(wlnk.c_str(), TRUE));
            ppf->Release();
        }
        psl->Release();
    }
    if (SUCCEEDED(hr_com)) CoUninitialize();
    return ok;
}

bool run_windows_command_line(const std::string& cmd_line,
                              const std::string& work_dir,
                              bool async,
                              DWORD& exit_code_out,
                              std::string& err) {
    std::wstring wcmd = utf8_to_wstring(cmd_line);
    std::wstring wdir = work_dir.empty() ? L"" : utf8_to_wstring(work_dir);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_buf(wcmd.begin(), wcmd.end());
    cmd_buf.push_back(L'\0');

    if (!CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr,
                        wdir.empty() ? nullptr : wdir.c_str(), &si, &pi)) {
        err = "CreateProcessW failed (Win32 error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    if (async) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        exit_code_out = 0;
        return true;
    }
    DWORD wait_rc = WaitForSingleObject(pi.hProcess, 120000);
    if (wait_rc == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        err = "CustomAction process timed out after 120s.";
        return false;
    }
    GetExitCodeProcess(pi.hProcess, &exit_code_out);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
#endif

bool write_ini_entry(const std::string& ini_path,
                     const std::string& section,
                     const std::string& key,
                     const std::string& value,
                     std::string& err) {
    std::string dir = utf8_from_fs_path(fs_path_from_utf8(ini_path).parent_path());
    if (!dir.empty() && !create_directories_long(dir, err)) return false;
#ifdef _WIN32
    BOOL ok = WritePrivateProfileStringW(utf8_to_wstring(section).c_str(),
                                         utf8_to_wstring(key).c_str(),
                                         utf8_to_wstring(value).c_str(),
                                         utf8_to_wstring(ini_path).c_str());
    if (!ok) {
        err = "WritePrivateProfileStringW failed for '" + ini_path + "'";
        return false;
    }
    return true;
#else
    std::vector<std::string> lines;
    {
        std::ifstream in(fs_path_from_utf8(ini_path));
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    std::string sec_hdr = "[" + section + "]";
    bool in_sec = false, updated = false, found_sec = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string t = trim_ws(lines[i]);
        if (!t.empty() && t.front() == '[' && t.back() == ']') {
            if (in_sec && !updated) {
                lines.insert(lines.begin() + static_cast<ptrdiff_t>(i), key + "=" + value);
                updated = true;
                break;
            }
            in_sec = iequals_ascii(t, sec_hdr);
            if (in_sec) found_sec = true;
        } else if (in_sec) {
            auto eq = t.find('=');
            if (eq != std::string::npos && iequals_ascii(trim_ws(t.substr(0, eq)), key)) {
                lines[i] = key + "=" + value;
                updated = true;
                break;
            }
        }
    }
    if (!updated) {
        if (!found_sec) lines.push_back(sec_hdr);
        lines.push_back(key + "=" + value);
    }
    std::ofstream out(fs_path_from_utf8(ini_path), std::ios::trunc);
    if (!out) { err = "Failed writing INI file '" + ini_path + "'"; return false; }
    for (const auto& l : lines) out << l << "\n";
    return true;
#endif
}

} // namespace

// ============================================================================
// InstallReceipt JSON Serialization
// ============================================================================

std::string InstallReceipt::to_json() const {
    std::ostringstream o;
    o << "{\n"
      << "  \"product_code\": " << json_quote(product_code) << ",\n"
      << "  \"product_name\": " << json_quote(product_name) << ",\n"
      << "  \"product_version\": " << json_quote(product_version) << ",\n"
      << "  \"manufacturer\": " << json_quote(manufacturer) << ",\n"
      << "  \"package_path\": " << json_quote(package_path) << ",\n"
      << "  \"install_dir\": " << json_quote(install_dir) << ",\n"
      << "  \"installed_at_utc\": " << json_quote(installed_at_utc) << ",\n"
      << "  \"per_user\": " << (per_user ? "true" : "false") << ",\n"
      << "  \"portable\": " << (portable ? "true" : "false") << ",\n";

    auto dump_arr = [&](const char* k, const std::vector<std::string>& arr, bool comma) {
        o << "  \"" << k << "\": [";
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) o << ", ";
            o << json_quote(arr[i]);
        }
        o << "]" << (comma ? "," : "") << "\n";
    };
    dump_arr("files", files, true);
    dump_arr("directories", directories, true);
    dump_arr("shortcuts", shortcuts, true);

    o << "  \"registry\": [";
    for (size_t i = 0; i < registry.size(); ++i) {
        if (i > 0) o << ", ";
        o << "{\"root\": " << json_quote(registry[i].root)
          << ", \"key\": " << json_quote(registry[i].key)
          << ", \"value_name\": " << json_quote(registry[i].value_name)
          << ", \"key_created\": " << (registry[i].key_created ? "true" : "false") << "}";
    }
    o << "],\n";

    o << "  \"env_vars\": [";
    for (size_t i = 0; i < env_vars.size(); ++i) {
        if (i > 0) o << ", ";
        o << "{\"name\": " << json_quote(env_vars[i].name)
          << ", \"system_scope\": " << (env_vars[i].system_scope ? "true" : "false") << "}";
    }
    o << "]\n}\n";
    return o.str();
}

bool InstallReceipt::from_json(const std::string& js, InstallReceipt& out) {
    out = InstallReceipt{};
    if (!extract_json_string_field(js, "product_code", out.product_code)) return false;
    extract_json_string_field(js, "product_name", out.product_name);
    extract_json_string_field(js, "product_version", out.product_version);
    extract_json_string_field(js, "manufacturer", out.manufacturer);
    extract_json_string_field(js, "package_path", out.package_path);
    extract_json_string_field(js, "install_dir", out.install_dir);
    extract_json_string_field(js, "installed_at_utc", out.installed_at_utc);
    out.per_user = extract_json_bool_field(js, "per_user", false);
    out.portable = extract_json_bool_field(js, "portable", false);
    out.files = extract_json_string_array(js, "files");
    out.directories = extract_json_string_array(js, "directories");
    out.shortcuts = extract_json_string_array(js, "shortcuts");

    // Parse registry objects array
    size_t rp = js.find("\"registry\"");
    if (rp != std::string::npos) {
        size_t lb = js.find('[', rp);
        size_t rb = (lb != std::string::npos) ? js.find(']', lb) : std::string::npos;
        if (lb != std::string::npos && rb != std::string::npos) {
            size_t cur = lb;
            while (cur < rb) {
                size_t ob = js.find('{', cur);
                if (ob == std::string::npos || ob >= rb) break;
                size_t cb = js.find('}', ob);
                if (cb == std::string::npos || cb > rb) break;
                std::string obj = js.substr(ob, cb - ob + 1);
                InstalledRegRecord rec;
                extract_json_string_field(obj, "root", rec.root);
                extract_json_string_field(obj, "key", rec.key);
                extract_json_string_field(obj, "value_name", rec.value_name);
                rec.key_created = extract_json_bool_field(obj, "key_created", false);
                if (!rec.root.empty() && !rec.key.empty()) out.registry.push_back(std::move(rec));
                cur = cb + 1;
            }
        }
    }

    // Parse env_vars objects array
    size_t ep = js.find("\"env_vars\"");
    if (ep != std::string::npos) {
        size_t lb = js.find('[', ep);
        size_t rb = (lb != std::string::npos) ? js.find(']', lb) : std::string::npos;
        if (lb != std::string::npos && rb != std::string::npos) {
            size_t cur = lb;
            while (cur < rb) {
                size_t ob = js.find('{', cur);
                if (ob == std::string::npos || ob >= rb) break;
                size_t cb = js.find('}', ob);
                if (cb == std::string::npos || cb > rb) break;
                std::string obj = js.substr(ob, cb - ob + 1);
                InstalledEnvRecord rec;
                extract_json_string_field(obj, "name", rec.name);
                rec.system_scope = extract_json_bool_field(obj, "system_scope", true);
                if (!rec.name.empty()) out.env_vars.push_back(std::move(rec));
                cur = cb + 1;
            }
        }
    }
    return true;
}

// ============================================================================
// Public Static Helpers
// ============================================================================

std::string MsiDirectInstaller::format_string(const std::string& tmpl,
                                              const std::map<std::string, std::string>& props,
                                              const std::map<std::string, std::string>& file_paths) {
    std::string out;
    out.reserve(tmpl.size());
    size_t i = 0;
    while (i < tmpl.size()) {
        if (tmpl[i] == '[') {
            size_t close = tmpl.find(']', i + 1);
            if (close != std::string::npos) {
                std::string tok = tmpl.substr(i + 1, close - i - 1);
                if (tok == "~") {
                    out.push_back('\0');
                } else if (tok.size() == 2 && tok[0] == '\\') {
                    out.push_back(tok[1]);
                } else if (tok.size() > 1 && tok[0] == '%') {
                    out += get_env_utf8(tok.substr(1));
                } else if (tok.size() > 1 && (tok[0] == '#' || tok[0] == '!')) {
                    auto fit = file_paths.find(tok.substr(1));
                    if (fit != file_paths.end()) out += fit->second;
                } else if (tok.size() > 1 && tok[0] == '$') {
                    // Component directory lookup if available
                    out += lookup_prop_ci(props, tok.substr(1));
                } else {
                    out += lookup_prop_ci(props, tok);
                }
                i = close + 1;
                continue;
            }
        }
        out.push_back(tmpl[i++]);
    }
    return out;
}

bool MsiDirectInstaller::evaluate_condition(const std::string& expr,
                                            const std::map<std::string, std::string>& props) {
    std::string trimmed = trim_ws(expr);
    if (trimmed.empty()) return true;
    CondParser p{trimmed, props, 0};
    return p.parse_or();
}

std::string MsiDirectInstaller::default_receipt_dir(bool per_user) {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 2]{};
    int csidl = per_user ? CSIDL_LOCAL_APPDATA : CSIDL_COMMON_APPDATA;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, buf))) {
        return utf8_from_fs_path(std::filesystem::path(buf) / L"LessMSI" / L"Installed");
    }
    return "C:\\ProgramData\\LessMSI\\Installed";
#else
    (void)per_user;
    std::string home = get_env_utf8("HOME");
    if (!home.empty()) return home + "/.local/share/lessmsi/installed";
    return "/tmp/lessmsi_installed";
#endif
}

std::vector<InstallReceipt> MsiDirectInstaller::list_installed(const std::string& receipt_dir_override) {
    std::vector<InstallReceipt> res;
    std::vector<std::string> dirs;
    if (!receipt_dir_override.empty()) {
        dirs.push_back(receipt_dir_override);
    } else {
        dirs.push_back(default_receipt_dir(false));
        std::string udir = default_receipt_dir(true);
        if (udir != dirs[0]) dirs.push_back(udir);
    }

    std::set<std::string> seen_codes;
    for (const auto& d : dirs) {
        std::error_code ec;
        auto dp = fs_path_from_utf8(d);
        if (!std::filesystem::exists(dp, ec)) continue;
        for (const auto& entry : std::filesystem::directory_iterator(dp, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (!ends_with_ci(utf8_from_fs_path(entry.path()), ".json")) continue;
            std::vector<uint8_t> bytes;
            std::string err;
            if (!read_entire_file_long(utf8_from_fs_path(entry.path()), bytes, err)) continue;
            InstallReceipt rec;
            if (InstallReceipt::from_json(std::string(bytes.begin(), bytes.end()), rec)) {
                std::string k = to_lower_ascii(rec.product_code);
                if (seen_codes.insert(k).second) res.push_back(std::move(rec));
            }
        }
    }
    return res;
}

bool MsiDirectInstaller::find_receipt(const std::string& product_code,
                                      InstallReceipt& out,
                                      std::string& receipt_path_out,
                                      const std::string& receipt_dir_override) {
    std::vector<std::string> dirs;
    if (!receipt_dir_override.empty()) {
        dirs.push_back(receipt_dir_override);
    } else {
        dirs.push_back(default_receipt_dir(false));
        std::string udir = default_receipt_dir(true);
        if (udir != dirs[0]) dirs.push_back(udir);
    }
    for (const auto& d : dirs) {
        std::error_code ec;
        auto dp = fs_path_from_utf8(d);
        if (!std::filesystem::exists(dp, ec)) continue;
        for (const auto& entry : std::filesystem::directory_iterator(dp, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string full = utf8_from_fs_path(entry.path());
            if (!ends_with_ci(full, ".json")) continue;
            std::vector<uint8_t> bytes;
            std::string err;
            if (!read_entire_file_long(full, bytes, err)) continue;
            InstallReceipt rec;
            if (InstallReceipt::from_json(std::string(bytes.begin(), bytes.end()), rec)) {
                if (iequals_ascii(rec.product_code, product_code)) {
                    out = std::move(rec);
                    receipt_path_out = full;
                    return true;
                }
            }
        }
    }
    return false;
}

// ============================================================================
// Direct Install Engine
// ============================================================================

InstallResult MsiDirectInstaller::install(const std::string& msi_path, const InstallOptions& options) {
    InstallResult res;

    std::ofstream log_stream;
    if (!options.log_file.empty()) {
        log_stream.open(fs_path_from_utf8(options.log_file), std::ios::trunc);
    }
    auto log_line = [&](const std::string& msg) {
        std::string line = "MSI (lessmsi-exec) [" + now_utc_iso() + "]: " + msg;
        if (log_stream) { log_stream << line << "\n"; log_stream.flush(); }
        if (options.log_cb) options.log_cb(line);
    };

    log_line("Starting direct install of '" + msi_path + "' (per_user=" +
             (options.per_user ? "1" : "0") + ", portable=" + (options.portable_install ? "1" : "0") +
             ", run_custom_actions=" + (options.run_custom_actions ? "1" : "0") +
             ", dry_run=" + (options.dry_run ? "1" : "0") + ")");

    MsiDatabase db;
    std::string err;
    if (!db.open(msi_path, err)) {
        res.fatal_error = err;
        res.msi_exit_code = 1619; // ERROR_INSTALL_PACKAGE_OPEN_FAILED
        log_line("ERROR 1619: " + err);
        return res;
    }

    // 1. Build Property map: standard Windows folders -> MSI Property table -> CLI overrides
    std::map<std::string, std::string> props;
    populate_standard_properties(props, options);

    if (db.table_exists("Property")) {
        MsiTable pt;
        if (db.read_table("Property", pt, err)) {
            int cp = pt.column_index("Property");
            int cv = pt.column_index("Value");
            if (cp >= 0 && cv >= 0) {
                for (const auto& r : pt.rows) {
                    std::string k = r[cp].as_string();
                    if (!k.empty()) props[k] = r[cv].as_string();
                }
            }
        }
    }
    for (const auto& kv : options.properties) {
        props[kv.first] = kv.second;
    }

    // If user passed ALLUSERS="" explicitly via CLI, treat as per-user
    bool effective_per_user = options.per_user;
    if (options.properties.count("ALLUSERS") && options.properties.at("ALLUSERS").empty()) {
        effective_per_user = true;
    }
    if (effective_per_user && !options.per_user) {
        InstallOptions adj = options;
        adj.per_user = true;
        populate_standard_properties(props, adj);
        for (const auto& kv : options.properties) props[kv.first] = kv.second;
    }

    res.product_code    = lookup_prop_ci(props, "ProductCode");
    res.product_name    = lookup_prop_ci(props, "ProductName");
    res.product_version = lookup_prop_ci(props, "ProductVersion");
    std::string manufacturer = lookup_prop_ci(props, "Manufacturer");
    if (res.product_code.empty()) {
        // Synthesize deterministic identifier for merge modules / legacy packages without ProductCode
        res.product_code = "{" + sha256_hex(reinterpret_cast<const uint8_t*>(msi_path.data()), msi_path.size()).substr(0, 32) + "}";
    }
    if (res.product_name.empty()) {
        res.product_name = utf8_from_fs_path(fs_path_from_utf8(msi_path).stem());
    }
    log_line("Product: " + res.product_name + " " + res.product_version + " (" + res.product_code + ")");

    // 2. Evaluate SetProperty (type 51) CustomActions early (before directory resolution)
    if (db.table_exists("CustomAction")) {
        MsiTable cat;
        if (db.read_table("CustomAction", cat, err)) {
            int c_type = cat.column_index("Type");
            int c_src  = cat.column_index("Source");
            int c_tgt  = cat.column_index("Target");
            if (c_type >= 0 && c_src >= 0 && c_tgt >= 0) {
                for (const auto& r : cat.rows) {
                    int base_type = r[c_type].as_int() & 0x3F;
                    if (base_type == 51) {
                        std::string pname = r[c_src].as_string();
                        if (!pname.empty() && options.properties.find(pname) == options.properties.end()) {
                            props[pname] = format_string(r[c_tgt].as_string(), props);
                        }
                    }
                }
            }
        }
    }

    // 3. Resolve Directory table to real absolute target paths
    std::unordered_map<std::string, DirNode> dir_nodes;
    if (db.table_exists("Directory")) {
        MsiTable dt;
        if (!db.read_table("Directory", dt, err)) {
            res.fatal_error = err;
            res.msi_exit_code = 1603;
            return res;
        }
        int c_id  = dt.column_index("Directory");
        int c_par = dt.column_index("Directory_Parent");
        int c_def = dt.column_index("DefaultDir");
        for (const auto& r : dt.rows) {
            DirNode dn;
            dn.id = r[c_id].as_string();
            dn.parent = (c_par >= 0) ? r[c_par].as_string() : "";
            std::string def = (c_def >= 0) ? r[c_def].as_string() : "";
            auto colon = def.find(':');
            std::string tgt = (colon != std::string::npos) ? def.substr(0, colon) : def;
            std::string sn, ln;
            MsiExtractor::split_msi_filename(tgt, sn, ln);
            dn.target_name = ln;
            dir_nodes[dn.id] = std::move(dn);
        }
    }

    std::map<std::string, std::string> resolved_dirs;
    for (const auto& kv : dir_nodes) {
        std::unordered_set<std::string> visiting;
        std::string derr;
        std::string full = resolve_dir_target(kv.first, dir_nodes, resolved_dirs, props, visiting, derr);
        if (!derr.empty()) {
            res.fatal_error = derr;
            res.msi_exit_code = 1603;
            log_line("ERROR: " + derr);
            return res;
        }
        if (!full.empty()) props[kv.first] = full;
    }

    // Apply SetDirectory (type 35) CustomActions now that directories are known
    if (db.table_exists("CustomAction")) {
        MsiTable cat;
        if (db.read_table("CustomAction", cat, err)) {
            int c_type = cat.column_index("Type");
            int c_src  = cat.column_index("Source");
            int c_tgt  = cat.column_index("Target");
            if (c_type >= 0 && c_src >= 0 && c_tgt >= 0) {
                for (const auto& r : cat.rows) {
                    int base_type = r[c_type].as_int() & 0x3F;
                    if (base_type == 35) {
                        std::string did = r[c_src].as_string();
                        if (!did.empty() && options.properties.find(did) == options.properties.end()) {
                            std::string val = ensure_trailing_sep(format_string(r[c_tgt].as_string(), props));
                            if (!val.empty()) {
                                props[did] = val;
                                resolved_dirs[did] = val;
                            }
                        }
                    }
                }
            }
        }
    }

    // Pick primary install_dir for receipt & ARP Display
    for (const char* k : {"INSTALLDIR", "INSTALLFOLDER", "APPLICATIONFOLDER", "APPDIR", "TARGETDIR"}) {
        std::string v = lookup_prop_ci(props, k);
        if (!v.empty()) { res.install_dir = strip_trailing_sep(v); break; }
    }

    // 4. Evaluate Features & Components to find active components
    std::set<std::string> enabled_features;
    std::string addlocal = lookup_prop_ci(props, "ADDLOCAL");
    bool addlocal_all = addlocal.empty() || iequals_ascii(addlocal, "ALL");
    if (!addlocal_all) {
        size_t p = 0;
        while (p < addlocal.size()) {
            size_t c = addlocal.find(',', p);
            std::string f = trim_ws((c == std::string::npos) ? addlocal.substr(p) : addlocal.substr(p, c - p));
            if (!f.empty()) enabled_features.insert(f);
            if (c == std::string::npos) break;
            p = c + 1;
        }
    } else if (db.table_exists("Feature")) {
        MsiTable ft;
        if (db.read_table("Feature", ft, err)) {
            int cf = ft.column_index("Feature");
            int cl = ft.column_index("Level");
            if (cf >= 0) {
                for (const auto& r : ft.rows) {
                    int lvl = (cl >= 0) ? r[cl].as_int() : 1;
                    if (lvl > 0) enabled_features.insert(r[cf].as_string());
                }
            }
        }
    }

    std::set<std::string> feature_components;
    if (db.table_exists("FeatureComponents") && !enabled_features.empty()) {
        MsiTable fct;
        if (db.read_table("FeatureComponents", fct, err)) {
            int cf = fct.column_index("Feature_");
            int cc = fct.column_index("Component_");
            if (cf >= 0 && cc >= 0) {
                for (const auto& r : fct.rows) {
                    if (enabled_features.count(r[cf].as_string())) {
                        feature_components.insert(r[cc].as_string());
                    }
                }
            }
        }
    }

    std::unordered_map<std::string, std::string> comp_dir;
    std::set<std::string> active_components;
    if (db.table_exists("Component")) {
        MsiTable ct;
        if (db.read_table("Component", ct, err)) {
            int cc = ct.column_index("Component");
            int cd = ct.column_index("Directory_");
            int ccond = ct.column_index("Condition");
            for (const auto& r : ct.rows) {
                std::string cid = r[cc].as_string();
                std::string dir_id = (cd >= 0) ? r[cd].as_string() : "";
                std::string cond = (ccond >= 0) ? r[ccond].as_string() : "";
                comp_dir[cid] = dir_id;
                bool in_feat = feature_components.empty() || feature_components.count(cid) > 0;
                if (in_feat && evaluate_condition(cond, props)) {
                    active_components.insert(cid);
                }
            }
        }
    }

    // 5. Build active File installation map (FileKey -> target absolute path)
    struct FileTarget {
        std::string file_key;
        std::string component;
        std::string long_name;
        std::string short_name;
        std::string dest_path;
        std::string dest_dir;
    };
    std::vector<FileTarget> file_targets;
    std::unordered_map<std::string, size_t> key_to_idx;
    std::unordered_map<std::string, size_t> key_ci_to_idx;
    std::map<std::string, std::string> file_paths_map;

    if (db.table_exists("File")) {
        MsiTable ft;
        if (!db.read_table("File", ft, err)) {
            res.fatal_error = err;
            res.msi_exit_code = 1603;
            return res;
        }
        int cf = ft.column_index("File");
        int cc = ft.column_index("Component_");
        int cn = ft.column_index("FileName");
        for (const auto& r : ft.rows) {
            std::string fkey = r[cf].as_string();
            std::string comp = (cc >= 0) ? r[cc].as_string() : "";
            if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
            std::string sn, ln;
            MsiExtractor::split_msi_filename(r[cn].as_string(), sn, ln);
            if (!MsiExtractor::validate_path_component(ln, err)) {
                res.fatal_error = err;
                res.msi_exit_code = 1603;
                return res;
            }
            std::string dir_id = comp_dir.count(comp) ? comp_dir[comp] : "TARGETDIR";
            std::string dir_path = resolved_dirs.count(dir_id) ? resolved_dirs[dir_id] : lookup_prop_ci(props, "TARGETDIR");
            std::string dest = join_native_path(strip_trailing_sep(dir_path), ln);

            size_t idx = file_targets.size();
            file_targets.push_back({fkey, comp, ln, sn, dest, strip_trailing_sep(dir_path)});
            key_to_idx[fkey] = idx;
            key_ci_to_idx[to_lower_ascii(fkey)] = idx;
            file_paths_map[fkey] = dest;
        }
    }

    // Refine primary install_dir if still just drive root
    if (!file_targets.empty() && (res.install_dir.size() <= 3 || res.install_dir == strip_trailing_sep(lookup_prop_ci(props, "TARGETDIR")))) {
        res.install_dir = file_targets[0].dest_dir;
    }

    InstallReceipt receipt;
    receipt.product_code = res.product_code;
    receipt.product_name = res.product_name;
    receipt.product_version = res.product_version;
    receipt.manufacturer = manufacturer;
    receipt.package_path = msi_path;
    receipt.install_dir = res.install_dir;
    receipt.installed_at_utc = now_utc_iso();
    receipt.per_user = effective_per_user;
    receipt.portable = options.portable_install;

    std::set<std::string> created_dirs;

    // 6. Extract files from CABs / loose files directly into target install directories
    auto find_target = [&](const std::string& cab_name) -> const FileTarget* {
        auto it = key_to_idx.find(cab_name);
        if (it != key_to_idx.end()) return &file_targets[it->second];
        auto it2 = key_ci_to_idx.find(to_lower_ascii(cab_name));
        if (it2 != key_ci_to_idx.end()) return &file_targets[it2->second];
        return nullptr;
    };

    if (options.dry_run) {
        res.files_installed = static_cast<int>(file_targets.size());
        log_line("[DRY-RUN] Would install " + std::to_string(file_targets.size()) + " file(s) to '" + res.install_dir + "'.");
    } else {
        // Collect CAB volumes (embedded & external)
        std::vector<CabVolumeInput> raw_vols;
        std::set<std::string> seen_cabs;
        bool has_empty_cab = false;

        if (db.table_exists("Media")) {
            MsiTable mt;
            if (db.read_table("Media", mt, err)) {
                int c_cab = mt.column_index("Cabinet");
                if (c_cab >= 0) {
                    for (const auto& r : mt.rows) {
                        std::string cname = trim_ws(r[c_cab].as_string());
                        if (cname.empty()) { has_empty_cab = true; continue; }
                        if (cname[0] == '#') {
                            std::string sname = cname.substr(1);
                            std::string ck = "emb:" + to_lower_ascii(sname);
                            if (!seen_cabs.insert(ck).second) continue;
                            const CfbfEntry* st = db.storage().find_root_stream_ci(sname);
                            if (!st) {
                                std::string w = "Embedded cabinet '#" + sname + "' not found.";
                                res.warnings.push_back(w);
                                log_line("WARN: " + w);
                                continue;
                            }
                            std::vector<uint8_t> bytes;
                            std::string serr;
                            if (db.storage().read_stream(*st, bytes, serr) &&
                                CabArchive::has_folders(bytes.data(), bytes.size())) {
                                raw_vols.push_back({sname, std::move(bytes)});
                            }
                        } else {
                            std::string ck = "ext:" + to_lower_ascii(cname);
                            if (!seen_cabs.insert(ck).second) continue;
                            auto mdir = fs_path_from_utf8(msi_path).parent_path();
                            std::string full = utf8_from_fs_path(mdir / fs_path_from_utf8(cname));
                            if (!file_exists_long(full)) {
                                std::string w = "External cabinet '" + full + "' not found.";
                                if (options.ignore_missing_cabs) {
                                    res.warnings.push_back(w);
                                    log_line("WARN: " + w);
                                    continue;
                                }
                                res.fatal_error = w;
                                res.msi_exit_code = 1603;
                                log_line("ERROR: " + w);
                                return res;
                            }
                            std::vector<uint8_t> bytes;
                            std::string rerr;
                            if (read_entire_file_long(full, bytes, rerr) &&
                                CabArchive::has_folders(bytes.data(), bytes.size())) {
                                raw_vols.push_back({cname, std::move(bytes)});
                            }
                        }
                    }
                }
            }
        }

        if (raw_vols.empty()) {
            for (const auto* st : db.storage().list_all_streams()) {
                if (st->is_table) continue;
                std::vector<uint8_t> bytes;
                std::string serr;
                if (db.storage().read_stream(*st, bytes, serr) &&
                    CabArchive::has_folders(bytes.data(), bytes.size())) {
                    raw_vols.push_back({st->decoded_name, std::move(bytes)});
                }
            }
        }

        // Chain multi-volume CABs and extract active files directly to final install paths
        std::vector<CabHeaderInfo> hdrs(raw_vols.size());
        for (size_t i = 0; i < raw_vols.size(); ++i) {
            CabArchive::peek_header(raw_vols[i].data.data(), raw_vols[i].data.size(), hdrs[i]);
        }
        std::vector<bool> used(raw_vols.size(), false);
        std::set<std::string> extracted_keys;

        for (size_t i = 0; i < raw_vols.size(); ++i) {
            if (used[i]) continue;
            std::vector<const CabVolumeInput*> chain;
            size_t cur = i;
            while (!used[cur]) {
                used[cur] = true;
                chain.push_back(&raw_vols[cur]);
                int nxt = -1;
                if (hdrs[cur].flags & 0x0002u) {
                    for (size_t j = 0; j < raw_vols.size(); ++j) {
                        if (!used[j] &&
                            ((!hdrs[cur].next_cabinet.empty() && iequals_ascii(raw_vols[j].name, hdrs[cur].next_cabinet)) ||
                             (hdrs[j].set_id == hdrs[cur].set_id && hdrs[j].cab_index == hdrs[cur].cab_index + 1))) {
                            nxt = static_cast<int>(j);
                            break;
                        }
                    }
                }
                if (nxt < 0) break;
                cur = static_cast<size_t>(nxt);
            }
            CabArchive arch;
            std::string aerr;
            if (!arch.open_volumes(chain, aerr)) {
                res.warnings.push_back(aerr);
                continue;
            }
            std::string cerr;
            bool ok = arch.extract_files(
                [&](const CabFileEntry& ce) { return find_target(ce.filename) != nullptr; },
                [&](const CabFileEntry& ce, const uint8_t* ptr, size_t len) {
                    const FileTarget* ft = find_target(ce.filename);
                    if (!ft) return true;
                    std::string werr;
                    if (!create_directories_long(ft->dest_dir, werr) ||
                        !write_file_long(ft->dest_path, ptr, len, ce.dos_date, ce.dos_time, ce.attribs, werr)) {
                        res.warnings.push_back(werr);
                        log_line("ERROR writing " + ft->dest_path + ": " + werr);
                        if (!options.continue_on_error) {
                            res.fatal_error = werr;
                            return false;
                        }
                        return true;
                    }
                    created_dirs.insert(ft->dest_dir);
                    receipt.files.push_back(ft->dest_path);
                    extracted_keys.insert(ft->file_key);
                    res.files_installed++;
                    return true;
                },
                cerr, 1);
            if (!ok && !res.fatal_error.empty()) {
                res.msi_exit_code = 1603;
                return res;
            }
        }

        // Loose / uncompressed files beside the MSI
        if (has_empty_cab || raw_vols.empty()) {
            auto mdir = fs_path_from_utf8(msi_path).parent_path();
            for (const auto& ft : file_targets) {
                if (extracted_keys.count(ft.file_key)) continue;
                std::string cand = utf8_from_fs_path(mdir / fs_path_from_utf8(ft.long_name));
                if (!file_exists_long(cand)) cand = utf8_from_fs_path(mdir / fs_path_from_utf8(ft.short_name));
                if (file_exists_long(cand)) {
                    std::vector<uint8_t> bytes;
                    std::string rerr, werr;
                    if (read_entire_file_long(cand, bytes, rerr) &&
                        create_directories_long(ft.dest_dir, werr) &&
                        write_file_long(ft.dest_path, bytes.data(), bytes.size(), 0, 0, 0, werr)) {
                        created_dirs.insert(ft.dest_dir);
                        receipt.files.push_back(ft.dest_path);
                        res.files_installed++;
                    }
                }
            }
        }

        // CreateFolder table
        if (db.table_exists("CreateFolder")) {
            MsiTable cft;
            if (db.read_table("CreateFolder", cft, err)) {
                int cd = cft.column_index("Directory_");
                int cc = cft.column_index("Component_");
                for (const auto& r : cft.rows) {
                    std::string comp = (cc >= 0) ? r[cc].as_string() : "";
                    if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
                    std::string did = (cd >= 0) ? r[cd].as_string() : "";
                    if (resolved_dirs.count(did)) {
                        std::string d = strip_trailing_sep(resolved_dirs[did]);
                        std::string werr;
                        if (create_directories_long(d, werr)) created_dirs.insert(d);
                    }
                }
            }
        }

        // DuplicateFile table
        if (db.table_exists("DuplicateFile")) {
            MsiTable dft;
            if (db.read_table("DuplicateFile", dft, err)) {
                int cc = dft.column_index("Component_");
                int cf = dft.column_index("File_");
                int cn = dft.column_index("DestName");
                int cd = dft.column_index("DestFolder");
                for (const auto& r : dft.rows) {
                    std::string comp = (cc >= 0) ? r[cc].as_string() : "";
                    if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
                    std::string fkey = (cf >= 0) ? r[cf].as_string() : "";
                    if (!file_paths_map.count(fkey)) continue;
                    std::string src = file_paths_map[fkey];
                    std::string dst_dir = (cd >= 0 && resolved_dirs.count(r[cd].as_string()))
                                              ? strip_trailing_sep(resolved_dirs[r[cd].as_string()])
                                              : utf8_from_fs_path(fs_path_from_utf8(src).parent_path());
                    std::string sn, ln;
                    std::string dname = (cn >= 0) ? r[cn].as_string() : "";
                    if (!dname.empty()) MsiExtractor::split_msi_filename(dname, sn, ln);
                    else ln = utf8_from_fs_path(fs_path_from_utf8(src).filename());
                    std::string dst = join_native_path(dst_dir, ln);
                    std::vector<uint8_t> bytes;
                    std::string rerr, werr;
                    if (read_entire_file_long(src, bytes, rerr) &&
                        create_directories_long(dst_dir, werr) &&
                        write_file_long(dst, bytes.data(), bytes.size(), 0, 0, 0, werr)) {
                        created_dirs.insert(dst_dir);
                        receipt.files.push_back(dst);
                        res.files_installed++;
                    }
                }
            }
        }

        log_line("Installed " + std::to_string(res.files_installed) + " file(s).");
    }

    // 7. Apply Registry table (real Win32 Registry or portable .reg sidecar)
    if (db.table_exists("Registry")) {
        if (options.portable_install || options.dry_run) {
            if (!options.dry_run && !res.install_dir.empty()) {
                std::string reg_text = MsiInspector::export_registry_reg(db, true);
                std::string sidecar = join_native_path(res.install_dir, "lessmsi-installed.reg");
                std::string werr;
                if (create_directories_long(res.install_dir, werr) &&
                    write_file_long(sidecar, reinterpret_cast<const uint8_t*>(reg_text.data()), reg_text.size(), 0, 0, 0, werr)) {
                    receipt.files.push_back(sidecar);
                    log_line("Wrote portable registry sidecar: " + sidecar);
                }
            }
        } else {
            MsiTable rt;
            if (db.read_table("Registry", rt, err)) {
                int c_root = rt.column_index("Root");
                int c_key  = rt.column_index("Key");
                int c_name = rt.column_index("Name");
                int c_val  = rt.column_index("Value");
                int c_comp = rt.column_index("Component_");
                for (const auto& r : rt.rows) {
                    std::string comp = (c_comp >= 0) ? r[c_comp].as_string() : "";
                    if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
                    int root_num = (c_root >= 0) ? r[c_root].as_int() : -1;
                    std::string root_str = "HKCU";
                    if (root_num == 0) root_str = effective_per_user ? "HKCU" : "HKCR";
                    else if (root_num == 1) root_str = "HKCU";
                    else if (root_num == 2) root_str = effective_per_user ? "HKCU" : "HKLM";
                    else if (root_num == 3) root_str = "HKU";
                    else root_str = effective_per_user ? "HKCU" : "HKLM";

                    std::string key = format_string((c_key >= 0) ? r[c_key].as_string() : "", props, file_paths_map);
                    if (root_num == 0 && effective_per_user) key = "Software\\Classes\\" + key;
                    std::string name = format_string((c_name >= 0) ? r[c_name].as_string() : "", props, file_paths_map);
                    std::string val  = format_string((c_val  >= 0) ? r[c_val].as_string()  : "", props, file_paths_map);
                    if (key.empty()) continue;

#ifdef _WIN32
                    bool created_k = false;
                    std::string rerr;
                    if (write_windows_registry_entry(root_str, key, name, val, created_k, rerr)) {
                        receipt.registry.push_back({root_str, key, name, created_k});
                        res.registry_written++;
                    } else {
                        res.warnings.push_back(rerr);
                        log_line("WARN: " + rerr);
                    }
#else
                    receipt.registry.push_back({root_str, key, name, false});
                    res.registry_written++;
#endif
                }
            }
            log_line("Applied " + std::to_string(res.registry_written) + " registry entry(ies).");
        }
    }

    // 8. Apply Shortcut table (real .lnk shortcuts on Windows)
    if (db.table_exists("Shortcut") && !options.portable_install && !options.dry_run) {
        MsiTable st;
        if (db.read_table("Shortcut", st, err)) {
            int c_dir  = st.column_index("Directory_");
            int c_name = st.column_index("Name");
            int c_comp = st.column_index("Component_");
            int c_tgt  = st.column_index("Target");
            int c_args = st.column_index("Arguments");
            int c_desc = st.column_index("Description");
            int c_wk   = st.column_index("WkDir");
            for (const auto& r : st.rows) {
                std::string comp = (c_comp >= 0) ? r[c_comp].as_string() : "";
                if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
                std::string did = (c_dir >= 0) ? r[c_dir].as_string() : "";
                if (!resolved_dirs.count(did)) continue;
                std::string sn, ln;
                MsiExtractor::split_msi_filename((c_name >= 0) ? r[c_name].as_string() : "", sn, ln);
                if (ln.empty()) continue;
                if (!ends_with_ci(ln, ".lnk")) ln += ".lnk";

                std::string target = format_string((c_tgt >= 0) ? r[c_tgt].as_string() : "", props, file_paths_map);
                // Advertised shortcuts reference Feature name; fall back to component's first installed file
                if (target.find('\\') == std::string::npos && target.find('/') == std::string::npos) {
                    for (const auto& ft : file_targets) {
                        if (ft.component == comp) { target = ft.dest_path; break; }
                    }
                }
                if (target.empty()) continue;

                std::string lnk_dir = strip_trailing_sep(resolved_dirs[did]);
                std::string lnk_path = join_native_path(lnk_dir, ln);
                std::string args = format_string((c_args >= 0) ? r[c_args].as_string() : "", props, file_paths_map);
                std::string desc = format_string((c_desc >= 0) ? r[c_desc].as_string() : "", props, file_paths_map);
                std::string wk   = (c_wk >= 0 && resolved_dirs.count(r[c_wk].as_string()))
                                       ? strip_trailing_sep(resolved_dirs[r[c_wk].as_string()])
                                       : utf8_from_fs_path(fs_path_from_utf8(target).parent_path());
#ifdef _WIN32
                std::string werr;
                if (create_directories_long(lnk_dir, werr) &&
                    create_windows_shortcut(lnk_path, target, args, wk, desc, target, 0)) {
                    created_dirs.insert(lnk_dir);
                    receipt.shortcuts.push_back(lnk_path);
                    res.shortcuts_created++;
                }
#else
                (void)args; (void)desc; (void)wk;
                receipt.shortcuts.push_back(lnk_path);
                res.shortcuts_created++;
#endif
            }
        }
        if (res.shortcuts_created > 0) {
            log_line("Created " + std::to_string(res.shortcuts_created) + " shortcut(s).");
        }
    }

    // 9. Apply IniFile table
    if (db.table_exists("IniFile") && !options.dry_run) {
        MsiTable it;
        if (db.read_table("IniFile", it, err)) {
            int c_fn   = it.column_index("FileName");
            int c_dir  = it.column_index("DirProperty");
            int c_sec  = it.column_index("Section");
            int c_key  = it.column_index("Key");
            int c_val  = it.column_index("Value");
            int c_comp = it.column_index("Component_");
            for (const auto& r : it.rows) {
                std::string comp = (c_comp >= 0) ? r[c_comp].as_string() : "";
                if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
                std::string sn, ln;
                MsiExtractor::split_msi_filename((c_fn >= 0) ? r[c_fn].as_string() : "", sn, ln);
                std::string dp = (c_dir >= 0) ? r[c_dir].as_string() : "";
                std::string base = resolved_dirs.count(dp) ? resolved_dirs[dp] : lookup_prop_ci(props, dp.empty() ? "WindowsFolder" : dp);
                if (base.empty() || ln.empty()) continue;
                std::string ini_path = join_native_path(strip_trailing_sep(base), ln);
                std::string sec = format_string((c_sec >= 0) ? r[c_sec].as_string() : "", props, file_paths_map);
                std::string key = format_string((c_key >= 0) ? r[c_key].as_string() : "", props, file_paths_map);
                std::string val = format_string((c_val >= 0) ? r[c_val].as_string() : "", props, file_paths_map);
                std::string ierr;
                if (write_ini_entry(ini_path, sec, key, val, ierr)) {
                    res.ini_written++;
                } else {
                    res.warnings.push_back(ierr);
                }
            }
        }
    }

    // 10. Apply Environment table (Windows host only when not portable/dry-run)
    if (db.table_exists("Environment") && !options.portable_install && !options.dry_run) {
        MsiTable et;
        if (db.read_table("Environment", et, err)) {
            int c_name = et.column_index("Name");
            int c_val  = et.column_index("Value");
            int c_comp = et.column_index("Component_");
            for (const auto& r : et.rows) {
                std::string comp = (c_comp >= 0) ? r[c_comp].as_string() : "";
                if (!active_components.empty() && !comp.empty() && !active_components.count(comp)) continue;
                std::string raw_name = (c_name >= 0) ? r[c_name].as_string() : "";
                bool sys_scope = (!effective_per_user && raw_name.find('*') != std::string::npos);
                std::string clean_name;
                for (char ch : raw_name) {
                    if (ch != '=' && ch != '+' && ch != '-' && ch != '!' && ch != '*') clean_name.push_back(ch);
                }
                std::string val = format_string((c_val >= 0) ? r[c_val].as_string() : "", props, file_paths_map);
                if (clean_name.empty()) continue;
#ifdef _WIN32
                std::string rk = sys_scope ? "HKLM" : "HKCU";
                std::string sub = sys_scope ? "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment" : "Environment";
                bool dummy = false;
                std::string rerr;
                if (write_windows_registry_entry(rk, sub, clean_name, val, dummy, rerr)) {
                    receipt.env_vars.push_back({clean_name, sys_scope});
                    res.env_written++;
                }
#else
                receipt.env_vars.push_back({clean_name, sys_scope});
                res.env_written++;
#endif
            }
#ifdef _WIN32
            if (res.env_written > 0) {
                DWORD_PTR dummy_res = 0;
                SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                                    reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 2000, &dummy_res);
            }
#endif
        }
    }

    // 11. Execute standard EXE / Script CustomActions ordered by InstallExecuteSequence
    if (db.table_exists("CustomAction") && !options.portable_install && !options.dry_run) {
        struct CaDef { int type = 0; std::string source; std::string target; };
        std::unordered_map<std::string, CaDef> ca_map;
        MsiTable cat;
        if (db.read_table("CustomAction", cat, err)) {
            int ca = cat.column_index("Action");
            int ct = cat.column_index("Type");
            int cs = cat.column_index("Source");
            int cg = cat.column_index("Target");
            for (const auto& r : cat.rows) {
                ca_map[r[ca].as_string()] = {
                    (ct >= 0) ? r[ct].as_int() : 0,
                    (cs >= 0) ? r[cs].as_string() : "",
                    (cg >= 0) ? r[cg].as_string() : ""
                };
            }
        }

        struct SeqItem { int seq = 0; std::string action; std::string cond; };
        std::vector<SeqItem> seq_items;
        if (db.table_exists("InstallExecuteSequence")) {
            MsiTable sqt;
            if (db.read_table("InstallExecuteSequence", sqt, err)) {
                int ca = sqt.column_index("Action");
                int cc = sqt.column_index("Condition");
                int cs = sqt.column_index("Sequence");
                for (const auto& r : sqt.rows) {
                    int s = (cs >= 0) ? r[cs].as_int() : 0;
                    std::string act = r[ca].as_string();
                    if (s > 0 && ca_map.count(act)) {
                        seq_items.push_back({s, act, (cc >= 0) ? r[cc].as_string() : ""});
                    }
                }
            }
        }
        std::sort(seq_items.begin(), seq_items.end(), [](const SeqItem& a, const SeqItem& b) { return a.seq < b.seq; });

        for (const auto& si : seq_items) {
            if (!evaluate_condition(si.cond, props)) continue;
            const auto& ca = ca_map[si.action];
            int base = ca.type & 0x3F;
            if (base == 35 || base == 51) continue; // Already evaluated in-process
            if (!options.run_custom_actions) {
                res.custom_actions_skipped++;
                log_line("Skipping CustomAction '" + si.action + "' (type " + std::to_string(ca.type) + ") [--no-custom-actions]");
                continue;
            }
#ifdef _WIN32
            bool ignore_err = (ca.type & 0x0040) != 0;
            bool is_async   = (ca.type & 0x0080) != 0;
            std::string cmd_line;
            std::string wk_dir = res.install_dir;
            std::string temp_file;

            if (base == 2) { // EXE stored in Binary table
                std::vector<uint8_t> bdata;
                std::string berr;
                if (db.read_table_stream("Binary", ca.source, bdata, berr)) {
                    temp_file = join_native_path(lookup_prop_ci(props, "TempFolder"), "lmsi_ca_" + si.action + ".exe");
                    if (write_file_long(temp_file, bdata.data(), bdata.size(), 0, 0, 0, berr)) {
                        cmd_line = "\"" + temp_file + "\" " + format_string(ca.target, props, file_paths_map);
                    }
                }
            } else if (base == 18) { // EXE installed via File table
                if (file_paths_map.count(ca.source)) {
                    cmd_line = "\"" + file_paths_map[ca.source] + "\" " + format_string(ca.target, props, file_paths_map);
                }
            } else if (base == 34) { // Command line in Directory
                if (resolved_dirs.count(ca.source)) wk_dir = strip_trailing_sep(resolved_dirs[ca.source]);
                cmd_line = format_string(ca.target, props, file_paths_map);
            } else if (base == 50) { // EXE path in Property
                std::string exe = lookup_prop_ci(props, ca.source);
                if (!exe.empty()) cmd_line = "\"" + exe + "\" " + format_string(ca.target, props, file_paths_map);
            } else if (base == 5 || base == 6 || base == 37 || base == 38) {
                // JScript (5/37) or VBScript (6/38) from Binary or inline text
                bool is_vb = (base == 6 || base == 38);
                std::string ext = is_vb ? ".vbs" : ".js";
                temp_file = join_native_path(lookup_prop_ci(props, "TempFolder"), "lmsi_ca_" + si.action + ext);
                std::string berr;
                if (base == 5 || base == 6) {
                    std::vector<uint8_t> bdata;
                    if (db.read_table_stream("Binary", ca.source, bdata, berr) &&
                        write_file_long(temp_file, bdata.data(), bdata.size(), 0, 0, 0, berr)) {
                        cmd_line = "cscript.exe //Nologo //B \"" + temp_file + "\"";
                    }
                } else {
                    std::string script = format_string(ca.target, props, file_paths_map);
                    if (write_file_long(temp_file, reinterpret_cast<const uint8_t*>(script.data()), script.size(), 0, 0, 0, berr)) {
                        cmd_line = "cscript.exe //Nologo //B \"" + temp_file + "\"";
                    }
                }
            } else {
                res.custom_actions_skipped++;
                log_line("Skipping unsupported CustomAction '" + si.action + "' (type " + std::to_string(ca.type) + ")");
                continue;
            }

            if (!cmd_line.empty()) {
                DWORD exit_code = 0;
                std::string cerr;
                log_line("Executing CustomAction '" + si.action + "': " + cmd_line);
                bool ran = run_windows_command_line(cmd_line, wk_dir, is_async, exit_code, cerr);
                if (!temp_file.empty() && !is_async) {
                    std::error_code ec;
                    std::filesystem::remove(fs_path_from_utf8(temp_file), ec);
                }
                if (ran) {
                    res.custom_actions_run++;
                    if (exit_code != 0 && !ignore_err) {
                        std::string w = "CustomAction '" + si.action + "' exited with code " + std::to_string(exit_code);
                        res.warnings.push_back(w);
                        log_line("WARN: " + w);
                    }
                } else {
                    res.warnings.push_back("CustomAction '" + si.action + "': " + cerr);
                    log_line("WARN: " + cerr);
                }
            }
#else
            res.custom_actions_skipped++;
            log_line("Skipping Windows CustomAction '" + si.action + "' on non-Windows host.");
#endif
        }
    }

    // 12. Save Install Receipt JSON & Register Add/Remove Programs (Uninstall) key
    receipt.directories.assign(created_dirs.begin(), created_dirs.end());
    // Sort deepest paths first so uninstall removes empty leaf directories cleanly
    std::sort(receipt.directories.begin(), receipt.directories.end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });

    if (!options.dry_run) {
        std::string rdir = !options.receipt_dir_override.empty()
                               ? options.receipt_dir_override
                               : (options.portable_install && !res.install_dir.empty()
                                      ? res.install_dir
                                      : default_receipt_dir(effective_per_user));
        std::string rpath = join_native_path(rdir, sanitize_guid_filename(res.product_code) + ".json");
        std::string rjson = receipt.to_json();
        std::string werr;
        if (create_directories_long(rdir, werr) &&
            write_file_long(rpath, reinterpret_cast<const uint8_t*>(rjson.data()), rjson.size(), 0, 0, 0, werr)) {
            res.receipt_path = rpath;
            log_line("Saved install receipt: " + rpath);
        }

#ifdef _WIN32
        if (!options.portable_install) {
            std::string arp_root = effective_per_user ? "HKCU" : "HKLM";
            std::string arp_key  = "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + res.product_code;
            wchar_t self_buf[MAX_PATH * 4]{};
            GetModuleFileNameW(nullptr, self_buf, MAX_PATH * 4);
            std::string exec_exe = utf8_from_fs_path(std::filesystem::path(self_buf).parent_path() / L"lessmsi-exec.exe");
            bool dummy = false;
            std::string aerr;
            write_windows_registry_entry(arp_root, arp_key, "DisplayName", res.product_name, dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "DisplayVersion", res.product_version, dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "Publisher", manufacturer, dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "InstallLocation", res.install_dir, dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "UninstallString",
                                         "\"" + exec_exe + "\" /x \"" + res.product_code + "\"", dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "QuietUninstallString",
                                         "\"" + exec_exe + "\" /x \"" + res.product_code + "\" /qn", dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "WindowsInstaller", "#0", dummy, aerr);
            write_windows_registry_entry(arp_root, arp_key, "InstalledBy", "LessMSI Direct Installer", dummy, aerr);
        }
#endif
    }

    res.success = true;
    res.msi_exit_code = 0;
    log_line("Direct install succeeded (exit code 0).");
    return res;
}

// ============================================================================
// Direct Uninstall Engine
// ============================================================================

UninstallResult MsiDirectInstaller::uninstall(const std::string& product_or_msi, const InstallOptions& options) {
    UninstallResult res;
    std::string product_code = product_or_msi;

    // If caller passed a path to an .msi file, extract ProductCode from its Property table
    if (file_exists_long(product_or_msi)) {
        MsiDatabase db;
        std::string err;
        if (db.open(product_or_msi, err) && db.table_exists("Property")) {
            MsiTable pt;
            if (db.read_table("Property", pt, err)) {
                int cp = pt.column_index("Property");
                int cv = pt.column_index("Value");
                if (cp >= 0 && cv >= 0) {
                    for (const auto& r : pt.rows) {
                        if (r[cp].as_string() == "ProductCode") {
                            product_code = r[cv].as_string();
                            break;
                        }
                    }
                }
            }
        }
    }

    InstallReceipt rec;
    std::string receipt_path;
    if (!find_receipt(product_code, rec, receipt_path, options.receipt_dir_override)) {
        res.fatal_error = "No LessMSI install receipt found for '" + product_code + "'.";
        res.msi_exit_code = 1605; // ERROR_UNKNOWN_PRODUCT
        return res;
    }

    res.product_code = rec.product_code;
    res.product_name = rec.product_name;

    if (options.dry_run) {
        res.files_removed = static_cast<int>(rec.files.size());
        res.shortcuts_removed = static_cast<int>(rec.shortcuts.size());
        res.registry_removed = static_cast<int>(rec.registry.size());
        res.success = true;
        res.msi_exit_code = 0;
        return res;
    }

    // Remove shortcuts
    for (const auto& sc : rec.shortcuts) {
        std::error_code ec;
        if (std::filesystem::remove(fs_path_from_utf8(sc), ec)) res.shortcuts_removed++;
    }

    // Remove files
    for (const auto& fp : rec.files) {
        std::error_code ec;
        auto p = fs_path_from_utf8(fp);
        if (std::filesystem::exists(p, ec)) {
#ifdef _WIN32
            SetFileAttributesW(to_win32_long_path(fp).c_str(), FILE_ATTRIBUTE_NORMAL);
#endif
            if (std::filesystem::remove(p, ec)) res.files_removed++;
        }
    }

    // Remove empty directories (deepest first)
    for (const auto& d : rec.directories) {
        std::error_code ec;
        auto p = fs_path_from_utf8(d);
        if (std::filesystem::exists(p, ec) && std::filesystem::is_empty(p, ec)) {
            if (std::filesystem::remove(p, ec)) res.dirs_removed++;
        }
    }

#ifdef _WIN32
    // Remove recorded registry values (and keys created by the installer if empty)
    for (auto it = rec.registry.rbegin(); it != rec.registry.rend(); ++it) {
        HKEY root = hkey_from_name(it->root);
        std::wstring wkey = utf8_to_wstring(it->key);
        HKEY hk = nullptr;
        if (RegOpenKeyExW(root, wkey.c_str(), 0, KEY_WRITE, &hk) == ERROR_SUCCESS) {
            if (it->value_name != "+" && it->value_name != "-" && it->value_name != "*") {
                std::wstring wn = utf8_to_wstring(it->value_name);
                if (RegDeleteValueW(hk, wn.empty() ? nullptr : wn.c_str()) == ERROR_SUCCESS) {
                    res.registry_removed++;
                }
            }
            RegCloseKey(hk);
        }
        if (it->key_created) {
            RegDeleteKeyW(root, wkey.c_str()); // Deletes only if empty
        }
    }

    // Remove recorded environment variables
    for (const auto& ev : rec.env_vars) {
        HKEY root = ev.system_scope ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
        const wchar_t* sub = ev.system_scope
                                 ? L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"
                                 : L"Environment";
        HKEY hk = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_WRITE, &hk) == ERROR_SUCCESS) {
            RegDeleteValueW(hk, utf8_to_wstring(ev.name).c_str());
            RegCloseKey(hk);
        }
    }

    // Remove Add/Remove Programs entry
    if (!rec.portable) {
        HKEY arp_root = rec.per_user ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
        std::wstring arp_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + utf8_to_wstring(rec.product_code);
        RegDeleteTreeW(arp_root, arp_key.c_str());
    }
#endif

    // Remove receipt JSON
    std::error_code ec;
    std::filesystem::remove(fs_path_from_utf8(receipt_path), ec);

    res.success = true;
    res.msi_exit_code = 0;
    return res;
}

// ============================================================================
// Administrative Extract (msiexec /a equivalent)
// ============================================================================

InstallResult MsiDirectInstaller::admin_extract(const std::string& msi_path,
                                                const std::string& target_dir,
                                                const InstallOptions& options) {
    InstallResult res;
    ExtractionOptions eopts;
    eopts.mode = ExtractionMode::Overwrite;
    eopts.msiexec_layout = true;
    eopts.continue_on_error = options.continue_on_error;
    eopts.ignore_missing_cabs = options.ignore_missing_cabs;
    eopts.num_threads = options.num_threads;

    auto er = MsiExtractor::extract_file(msi_path, target_dir, eopts);
    res.success = er.success;
    res.msi_exit_code = er.success ? 0 : 1603;
    res.install_dir = target_dir;
    res.files_installed = er.files_extracted;
    res.fatal_error = er.fatal_error;
    res.warnings = er.warnings;
    return res;
}

} // namespace lessmsi
