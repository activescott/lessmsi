#ifdef _WIN32

// Drop-in app-local msi.dll C-API replacement shim (lessmsi-msi.dll).
// Rename to msi.dll alongside any application or Wine prefix to intercept Windows Installer
// calls cleanly via LessMSI's zero-dependency C++17 engine without msiserver.

#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_installer.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using MSIHANDLE = unsigned long;
constexpr int kInstallStateAbsent  = 2;
constexpr int kInstallStateDefault = 5;
constexpr int kMsiNullInteger      = static_cast<int>(0x80000000u);

namespace {

enum class HandleKind { Database, View, Record, Package, Summary };

struct ShimRecord {
    std::vector<std::string> fields; // 1-indexed in MSI API (fields[0] = field 1)
    std::vector<bool> is_null;
};

struct ShimView {
    lessmsi::MsiTable table;
    std::vector<int> col_indices;
    size_t cursor = 0;
    bool executed = false;
};

struct ShimPackage {
    std::unique_ptr<lessmsi::MsiDatabase> db;
    std::map<std::string, std::string> props;
};

struct ShimSummary {
    lessmsi::SummaryInfo info;
};

struct HandleObj {
    HandleKind kind = HandleKind::Record;
    std::shared_ptr<lessmsi::MsiDatabase> db;
    std::shared_ptr<ShimView> view;
    std::shared_ptr<ShimRecord> rec;
    std::shared_ptr<ShimPackage> pkg;
    std::shared_ptr<ShimSummary> sum;
};

std::mutex g_mtx;
std::unordered_map<MSIHANDLE, HandleObj> g_handles;
MSIHANDLE g_next_handle = 100;
std::string g_log_file;
DWORD g_ui_level = 5;

MSIHANDLE alloc_handle(HandleObj obj) {
    std::lock_guard<std::mutex> lk(g_mtx);
    MSIHANDLE h = g_next_handle++;
    g_handles[h] = std::move(obj);
    return h;
}

bool get_handle(MSIHANDLE h, HandleObj& out) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_handles.find(h);
    if (it == g_handles.end()) return false;
    out = it->second;
    return true;
}

UINT copy_wstr_out(const std::string& utf8, LPWSTR buf, LPDWORD pcch) {
    if (!pcch) return ERROR_INVALID_PARAMETER;
    std::wstring w = lessmsi::utf8_to_wstring(utf8);
    if (!buf || *pcch == 0) {
        *pcch = static_cast<DWORD>(w.size());
        return ERROR_MORE_DATA;
    }
    if (*pcch <= w.size()) {
        if (*pcch > 0) {
            std::memcpy(buf, w.c_str(), (*pcch - 1) * sizeof(wchar_t));
            buf[*pcch - 1] = L'\0';
        }
        *pcch = static_cast<DWORD>(w.size());
        return ERROR_MORE_DATA;
    }
    std::memcpy(buf, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
    *pcch = static_cast<DWORD>(w.size());
    return ERROR_SUCCESS;
}

UINT copy_astr_out(const std::string& utf8, LPSTR buf, LPDWORD pcch) {
    if (!pcch) return ERROR_INVALID_PARAMETER;
    if (!buf || *pcch == 0) {
        *pcch = static_cast<DWORD>(utf8.size());
        return ERROR_MORE_DATA;
    }
    if (*pcch <= utf8.size()) {
        if (*pcch > 0) {
            std::memcpy(buf, utf8.c_str(), *pcch - 1);
            buf[*pcch - 1] = '\0';
        }
        *pcch = static_cast<DWORD>(utf8.size());
        return ERROR_MORE_DATA;
    }
    std::memcpy(buf, utf8.c_str(), utf8.size() + 1);
    *pcch = static_cast<DWORD>(utf8.size());
    return ERROR_SUCCESS;
}

void parse_msi_cmd_props(const std::string& cmd_line, lessmsi::InstallOptions& opts, bool& is_remove) {
    is_remove = false;
    size_t i = 0;
    while (i < cmd_line.size()) {
        while (i < cmd_line.size() && std::isspace(static_cast<unsigned char>(cmd_line[i]))) ++i;
        if (i >= cmd_line.size()) break;
        std::string tok;
        bool in_q = false;
        while (i < cmd_line.size()) {
            char c = cmd_line[i++];
            if (c == '"') { in_q = !in_q; continue; }
            if (!in_q && std::isspace(static_cast<unsigned char>(c))) break;
            tok.push_back(c);
        }
        auto eq = tok.find('=');
        if (eq != std::string::npos && eq > 0) {
            std::string k = tok.substr(0, eq);
            std::string v = tok.substr(eq + 1);
            if (lessmsi::iequals_ascii(k, "REMOVE") && lessmsi::iequals_ascii(v, "ALL")) {
                is_remove = true;
            }
            opts.properties[k] = v;
        }
    }
}

std::string parse_table_from_select(const std::string& sql, std::vector<std::string>& cols_out) {
    cols_out.clear();
    std::string up = sql;
    for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    size_t p_from = up.find("FROM");
    if (p_from == std::string::npos) return {};

    // Parse columns between SELECT and FROM
    size_t p_sel = up.find("SELECT");
    if (p_sel != std::string::npos && p_sel + 6 < p_from) {
        std::string clist = sql.substr(p_sel + 6, p_from - (p_sel + 6));
        size_t pos = 0;
        while (pos < clist.size()) {
            size_t comma = clist.find(',', pos);
            std::string item = (comma == std::string::npos) ? clist.substr(pos) : clist.substr(pos, comma - pos);
            std::string clean;
            for (char c : item) {
                if (c != '`' && !std::isspace(static_cast<unsigned char>(c))) clean.push_back(c);
            }
            if (!clean.empty() && clean != "*") cols_out.push_back(clean);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }

    size_t tstart = p_from + 4;
    while (tstart < sql.size() && (std::isspace(static_cast<unsigned char>(sql[tstart])) || sql[tstart] == '`')) ++tstart;
    size_t tend = tstart;
    while (tend < sql.size()) {
        unsigned char c = static_cast<unsigned char>(sql[tend]);
        if (std::isalnum(c) || c == '_') ++tend;
        else break;
    }
    return sql.substr(tstart, tend - tstart);
}

} // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH) {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_handles.clear();
    }
    return TRUE;
}

extern "C" UINT WINAPI MsiCloseHandle(MSIHANDLE hAny) {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_handles.erase(hAny) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

extern "C" UINT WINAPI MsiCloseAllHandles() {
    std::lock_guard<std::mutex> lk(g_mtx);
    UINT n = static_cast<UINT>(g_handles.size());
    g_handles.clear();
    return n;
}

extern "C" DWORD WINAPI MsiSetInternalUI(DWORD dwUILevel, HWND*) {
    DWORD prev = g_ui_level;
    g_ui_level = dwUILevel;
    return prev;
}

extern "C" UINT WINAPI MsiEnableLogW(DWORD, LPCWSTR szLogFile, DWORD) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_log_file = szLogFile ? lessmsi::wstring_to_utf8(szLogFile) : "";
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiEnableLogA(DWORD dwLogMode, LPCSTR szLogFile, DWORD dwLogAttributes) {
    std::wstring w = szLogFile ? lessmsi::utf8_to_wstring(szLogFile) : L"";
    return MsiEnableLogW(dwLogMode, w.empty() ? nullptr : w.c_str(), dwLogAttributes);
}

extern "C" UINT WINAPI MsiInstallProductW(LPCWSTR szPackagePath, LPCWSTR szCommandLine) {
    if (!szPackagePath) return ERROR_INVALID_PARAMETER;
    lessmsi::InstallOptions opts;
    opts.quiet = (g_ui_level <= 2);
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        opts.log_file = g_log_file;
    }
    bool is_remove = false;
    if (szCommandLine) parse_msi_cmd_props(lessmsi::wstring_to_utf8(szCommandLine), opts, is_remove);
    std::string pkg = lessmsi::wstring_to_utf8(szPackagePath);
    if (is_remove) {
        auto ur = lessmsi::MsiDirectInstaller::uninstall(pkg, opts);
        return static_cast<UINT>(ur.msi_exit_code);
    }
    auto ir = lessmsi::MsiDirectInstaller::install(pkg, opts);
    return static_cast<UINT>(ir.msi_exit_code);
}

extern "C" UINT WINAPI MsiInstallProductA(LPCSTR szPackagePath, LPCSTR szCommandLine) {
    if (!szPackagePath) return ERROR_INVALID_PARAMETER;
    std::wstring wp = lessmsi::utf8_to_wstring(szPackagePath);
    std::wstring wc = szCommandLine ? lessmsi::utf8_to_wstring(szCommandLine) : L"";
    return MsiInstallProductW(wp.c_str(), szCommandLine ? wc.c_str() : nullptr);
}

extern "C" UINT WINAPI MsiConfigureProductExW(LPCWSTR szProduct, int, int eInstallState, LPCWSTR szCommandLine) {
    if (!szProduct) return ERROR_INVALID_PARAMETER;
    lessmsi::InstallOptions opts;
    bool is_remove = (eInstallState == kInstallStateAbsent);
    if (szCommandLine) {
        bool rem2 = false;
        parse_msi_cmd_props(lessmsi::wstring_to_utf8(szCommandLine), opts, rem2);
        if (rem2) is_remove = true;
    }
    std::string prod = lessmsi::wstring_to_utf8(szProduct);
    if (is_remove) {
        return static_cast<UINT>(lessmsi::MsiDirectInstaller::uninstall(prod, opts).msi_exit_code);
    }
    lessmsi::InstallReceipt rec;
    std::string rpath;
    if (lessmsi::MsiDirectInstaller::find_receipt(prod, rec, rpath) && !rec.package_path.empty()) {
        return static_cast<UINT>(lessmsi::MsiDirectInstaller::install(rec.package_path, opts).msi_exit_code);
    }
    return ERROR_UNKNOWN_PRODUCT;
}

extern "C" UINT WINAPI MsiConfigureProductW(LPCWSTR szProduct, int iInstallLevel, int eInstallState) {
    return MsiConfigureProductExW(szProduct, iInstallLevel, eInstallState, nullptr);
}

extern "C" int WINAPI MsiQueryProductStateW(LPCWSTR szProduct) {
    if (!szProduct) return -2; // INSTALLSTATE_INVALIDARG
    lessmsi::InstallReceipt rec;
    std::string rpath;
    if (lessmsi::MsiDirectInstaller::find_receipt(lessmsi::wstring_to_utf8(szProduct), rec, rpath)) {
        return kInstallStateDefault;
    }
    return -1; // INSTALLSTATE_UNKNOWN
}

extern "C" int WINAPI MsiQueryProductStateA(LPCSTR szProduct) {
    if (!szProduct) return -2;
    std::wstring w = lessmsi::utf8_to_wstring(szProduct);
    return MsiQueryProductStateW(w.c_str());
}

extern "C" UINT WINAPI MsiGetProductInfoW(LPCWSTR szProduct, LPCWSTR szAttribute, LPWSTR lpValueBuf, LPDWORD pcchValueBuf) {
    if (!szProduct || !szAttribute) return ERROR_INVALID_PARAMETER;
    lessmsi::InstallReceipt rec;
    std::string rpath;
    if (!lessmsi::MsiDirectInstaller::find_receipt(lessmsi::wstring_to_utf8(szProduct), rec, rpath)) {
        return ERROR_UNKNOWN_PRODUCT;
    }
    std::string attr = lessmsi::wstring_to_utf8(szAttribute);
    std::string val;
    if (lessmsi::iequals_ascii(attr, "ProductName") || lessmsi::iequals_ascii(attr, "InstalledProductName")) val = rec.product_name;
    else if (lessmsi::iequals_ascii(attr, "VersionString")) val = rec.product_version;
    else if (lessmsi::iequals_ascii(attr, "Publisher")) val = rec.manufacturer;
    else if (lessmsi::iequals_ascii(attr, "InstallLocation")) val = rec.install_dir;
    else if (lessmsi::iequals_ascii(attr, "LocalPackage")) val = rec.package_path;
    else return ERROR_UNKNOWN_PROPERTY;
    return copy_wstr_out(val, lpValueBuf, pcchValueBuf);
}

extern "C" UINT WINAPI MsiGetProductInfoA(LPCSTR szProduct, LPCSTR szAttribute, LPSTR lpValueBuf, LPDWORD pcchValueBuf) {
    if (!szProduct || !szAttribute) return ERROR_INVALID_PARAMETER;
    lessmsi::InstallReceipt rec;
    std::string rpath;
    if (!lessmsi::MsiDirectInstaller::find_receipt(szProduct, rec, rpath)) return ERROR_UNKNOWN_PRODUCT;
    std::string attr = szAttribute;
    std::string val;
    if (lessmsi::iequals_ascii(attr, "ProductName") || lessmsi::iequals_ascii(attr, "InstalledProductName")) val = rec.product_name;
    else if (lessmsi::iequals_ascii(attr, "VersionString")) val = rec.product_version;
    else if (lessmsi::iequals_ascii(attr, "Publisher")) val = rec.manufacturer;
    else if (lessmsi::iequals_ascii(attr, "InstallLocation")) val = rec.install_dir;
    else if (lessmsi::iequals_ascii(attr, "LocalPackage")) val = rec.package_path;
    else return ERROR_UNKNOWN_PROPERTY;
    return copy_astr_out(val, lpValueBuf, pcchValueBuf);
}

extern "C" UINT WINAPI MsiEnumProductsW(DWORD iProductIndex, LPWSTR lpProductBuf) {
    if (!lpProductBuf) return ERROR_INVALID_PARAMETER;
    auto list = lessmsi::MsiDirectInstaller::list_installed();
    if (iProductIndex >= list.size()) return ERROR_NO_MORE_ITEMS;
    std::wstring w = lessmsi::utf8_to_wstring(list[iProductIndex].product_code);
    wcsncpy(lpProductBuf, w.c_str(), 38);
    lpProductBuf[38] = L'\0';
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiEnumProductsA(DWORD iProductIndex, LPSTR lpProductBuf) {
    if (!lpProductBuf) return ERROR_INVALID_PARAMETER;
    auto list = lessmsi::MsiDirectInstaller::list_installed();
    if (iProductIndex >= list.size()) return ERROR_NO_MORE_ITEMS;
    std::strncpy(lpProductBuf, list[iProductIndex].product_code.c_str(), 38);
    lpProductBuf[38] = '\0';
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiOpenDatabaseW(LPCWSTR szDatabasePath, LPCWSTR, MSIHANDLE* phDatabase) {
    if (!szDatabasePath || !phDatabase) return ERROR_INVALID_PARAMETER;
    auto db = std::make_shared<lessmsi::MsiDatabase>();
    std::string err;
    if (!db->open(lessmsi::wstring_to_utf8(szDatabasePath), err)) {
        return ERROR_OPEN_FAILED;
    }
    HandleObj obj;
    obj.kind = HandleKind::Database;
    obj.db = std::move(db);
    *phDatabase = alloc_handle(std::move(obj));
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiOpenDatabaseA(LPCSTR szDatabasePath, LPCSTR szPersist, MSIHANDLE* phDatabase) {
    if (!szDatabasePath) return ERROR_INVALID_PARAMETER;
    std::wstring wp = lessmsi::utf8_to_wstring(szDatabasePath);
    return MsiOpenDatabaseW(wp.c_str(), reinterpret_cast<LPCWSTR>(szPersist), phDatabase);
}

extern "C" UINT WINAPI MsiDatabaseOpenViewW(MSIHANDLE hDatabase, LPCWSTR szQuery, MSIHANDLE* phView) {
    if (!szQuery || !phView) return ERROR_INVALID_PARAMETER;
    HandleObj db_obj;
    if (!get_handle(hDatabase, db_obj) || db_obj.kind != HandleKind::Database || !db_obj.db) {
        return ERROR_INVALID_HANDLE;
    }
    std::string sql = lessmsi::wstring_to_utf8(szQuery);
    std::vector<std::string> req_cols;
    std::string tname = parse_table_from_select(sql, req_cols);
    if (tname.empty()) return ERROR_BAD_QUERY_SYNTAX;

    auto vw = std::make_shared<ShimView>();
    std::string err;
    if (!db_obj.db->read_table(tname, vw->table, err)) return ERROR_BAD_QUERY_SYNTAX;

    if (req_cols.empty()) {
        for (size_t i = 0; i < vw->table.columns.size(); ++i) vw->col_indices.push_back(static_cast<int>(i));
    } else {
        for (const auto& c : req_cols) {
            int idx = vw->table.column_index(c);
            if (idx < 0) return ERROR_BAD_QUERY_SYNTAX;
            vw->col_indices.push_back(idx);
        }
    }
    HandleObj vobj;
    vobj.kind = HandleKind::View;
    vobj.view = std::move(vw);
    *phView = alloc_handle(std::move(vobj));
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiDatabaseOpenViewA(MSIHANDLE hDatabase, LPCSTR szQuery, MSIHANDLE* phView) {
    if (!szQuery) return ERROR_INVALID_PARAMETER;
    std::wstring w = lessmsi::utf8_to_wstring(szQuery);
    return MsiDatabaseOpenViewW(hDatabase, w.c_str(), phView);
}

extern "C" UINT WINAPI MsiViewExecute(MSIHANDLE hView, MSIHANDLE) {
    HandleObj obj;
    if (!get_handle(hView, obj) || obj.kind != HandleKind::View || !obj.view) return ERROR_INVALID_HANDLE;
    obj.view->cursor = 0;
    obj.view->executed = true;
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiViewFetch(MSIHANDLE hView, MSIHANDLE* phRecord) {
    if (!phRecord) return ERROR_INVALID_PARAMETER;
    HandleObj obj;
    if (!get_handle(hView, obj) || obj.kind != HandleKind::View || !obj.view) return ERROR_INVALID_HANDLE;
    if (obj.view->cursor >= obj.view->table.rows.size()) return ERROR_NO_MORE_ITEMS;

    const auto& row = obj.view->table.rows[obj.view->cursor++];
    auto rec = std::make_shared<ShimRecord>();
    rec->fields.resize(obj.view->col_indices.size());
    rec->is_null.resize(obj.view->col_indices.size(), true);
    for (size_t i = 0; i < obj.view->col_indices.size(); ++i) {
        int ci = obj.view->col_indices[i];
        if (ci >= 0 && static_cast<size_t>(ci) < row.size() && !row[static_cast<size_t>(ci)].is_null()) {
            rec->fields[i] = row[static_cast<size_t>(ci)].as_string();
            rec->is_null[i] = false;
        }
    }
    HandleObj robj;
    robj.kind = HandleKind::Record;
    robj.rec = std::move(rec);
    *phRecord = alloc_handle(std::move(robj));
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiViewClose(MSIHANDLE hView) {
    HandleObj obj;
    if (!get_handle(hView, obj) || obj.kind != HandleKind::View || !obj.view) return ERROR_INVALID_HANDLE;
    obj.view->executed = false;
    obj.view->cursor = 0;
    return ERROR_SUCCESS;
}

extern "C" MSIHANDLE WINAPI MsiCreateRecord(UINT cParams) {
    auto rec = std::make_shared<ShimRecord>();
    rec->fields.resize(cParams);
    rec->is_null.resize(cParams, true);
    HandleObj obj;
    obj.kind = HandleKind::Record;
    obj.rec = std::move(rec);
    return alloc_handle(std::move(obj));
}

extern "C" UINT WINAPI MsiRecordGetFieldCount(MSIHANDLE hRecord) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return static_cast<UINT>(-1);
    return static_cast<UINT>(obj.rec->fields.size());
}

extern "C" BOOL WINAPI MsiRecordIsNull(MSIHANDLE hRecord, UINT iField) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return TRUE;
    if (iField == 0 || iField > obj.rec->is_null.size()) return TRUE;
    return obj.rec->is_null[iField - 1] ? TRUE : FALSE;
}

extern "C" int WINAPI MsiRecordGetInteger(MSIHANDLE hRecord, UINT iField) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return kMsiNullInteger;
    if (iField == 0 || iField > obj.rec->fields.size() || obj.rec->is_null[iField - 1]) return kMsiNullInteger;
    return std::atoi(obj.rec->fields[iField - 1].c_str());
}

extern "C" UINT WINAPI MsiRecordGetStringW(MSIHANDLE hRecord, UINT iField, LPWSTR szValueBuf, LPDWORD pcchValueBuf) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return ERROR_INVALID_HANDLE;
    if (iField == 0 || iField > obj.rec->fields.size() || obj.rec->is_null[iField - 1]) {
        return copy_wstr_out("", szValueBuf, pcchValueBuf);
    }
    return copy_wstr_out(obj.rec->fields[iField - 1], szValueBuf, pcchValueBuf);
}

extern "C" UINT WINAPI MsiRecordGetStringA(MSIHANDLE hRecord, UINT iField, LPSTR szValueBuf, LPDWORD pcchValueBuf) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return ERROR_INVALID_HANDLE;
    if (iField == 0 || iField > obj.rec->fields.size() || obj.rec->is_null[iField - 1]) {
        return copy_astr_out("", szValueBuf, pcchValueBuf);
    }
    return copy_astr_out(obj.rec->fields[iField - 1], szValueBuf, pcchValueBuf);
}

extern "C" UINT WINAPI MsiRecordSetStringW(MSIHANDLE hRecord, UINT iField, LPCWSTR szValue) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return ERROR_INVALID_HANDLE;
    if (iField == 0 || iField > obj.rec->fields.size()) return ERROR_INVALID_PARAMETER;
    if (!szValue) {
        obj.rec->fields[iField - 1].clear();
        obj.rec->is_null[iField - 1] = true;
    } else {
        obj.rec->fields[iField - 1] = lessmsi::wstring_to_utf8(szValue);
        obj.rec->is_null[iField - 1] = false;
    }
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiRecordSetInteger(MSIHANDLE hRecord, UINT iField, int iValue) {
    HandleObj obj;
    if (!get_handle(hRecord, obj) || obj.kind != HandleKind::Record || !obj.rec) return ERROR_INVALID_HANDLE;
    if (iField == 0 || iField > obj.rec->fields.size()) return ERROR_INVALID_PARAMETER;
    if (iValue == kMsiNullInteger) {
        obj.rec->fields[iField - 1].clear();
        obj.rec->is_null[iField - 1] = true;
    } else {
        obj.rec->fields[iField - 1] = std::to_string(iValue);
        obj.rec->is_null[iField - 1] = false;
    }
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiOpenPackageExW(LPCWSTR szPackagePath, DWORD, MSIHANDLE* hProduct) {
    if (!szPackagePath || !hProduct) return ERROR_INVALID_PARAMETER;
    auto pkg = std::make_shared<ShimPackage>();
    pkg->db = std::make_unique<lessmsi::MsiDatabase>();
    std::string err;
    if (!pkg->db->open(lessmsi::wstring_to_utf8(szPackagePath), err)) return ERROR_INSTALL_PACKAGE_OPEN_FAILED;
    if (pkg->db->table_exists("Property")) {
        lessmsi::MsiTable pt;
        if (pkg->db->read_table("Property", pt, err)) {
            int cp = pt.column_index("Property");
            int cv = pt.column_index("Value");
            if (cp >= 0 && cv >= 0) {
                for (const auto& r : pt.rows) pkg->props[r[cp].as_string()] = r[cv].as_string();
            }
        }
    }
    HandleObj obj;
    obj.kind = HandleKind::Package;
    obj.pkg = std::move(pkg);
    *hProduct = alloc_handle(std::move(obj));
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiOpenPackageW(LPCWSTR szPackagePath, MSIHANDLE* hProduct) {
    return MsiOpenPackageExW(szPackagePath, 0, hProduct);
}

extern "C" UINT WINAPI MsiGetPropertyW(MSIHANDLE hInstall, LPCWSTR szName, LPWSTR szValueBuf, LPDWORD pcchValueBuf) {
    if (!szName) return ERROR_INVALID_PARAMETER;
    HandleObj obj;
    if (!get_handle(hInstall, obj) || obj.kind != HandleKind::Package || !obj.pkg) return ERROR_INVALID_HANDLE;
    std::string k = lessmsi::wstring_to_utf8(szName);
    auto it = obj.pkg->props.find(k);
    return copy_wstr_out(it != obj.pkg->props.end() ? it->second : "", szValueBuf, pcchValueBuf);
}

extern "C" UINT WINAPI MsiSetPropertyW(MSIHANDLE hInstall, LPCWSTR szName, LPCWSTR szValue) {
    if (!szName) return ERROR_INVALID_PARAMETER;
    HandleObj obj;
    if (!get_handle(hInstall, obj) || obj.kind != HandleKind::Package || !obj.pkg) return ERROR_INVALID_HANDLE;
    std::string k = lessmsi::wstring_to_utf8(szName);
    if (!szValue || szValue[0] == L'\0') obj.pkg->props.erase(k);
    else obj.pkg->props[k] = lessmsi::wstring_to_utf8(szValue);
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiGetSummaryInformationW(MSIHANDLE hDatabase, LPCWSTR szDatabasePath, UINT, MSIHANDLE* phSummaryInfo) {
    if (!phSummaryInfo) return ERROR_INVALID_PARAMETER;
    auto sum = std::make_shared<ShimSummary>();
    std::string err;
    if (hDatabase != 0) {
        HandleObj obj;
        if (!get_handle(hDatabase, obj) || obj.kind != HandleKind::Database || !obj.db) return ERROR_INVALID_HANDLE;
        if (!obj.db->summary_info(sum->info, err)) return ERROR_FUNCTION_FAILED;
    } else if (szDatabasePath) {
        lessmsi::MsiDatabase db;
        if (!db.open(lessmsi::wstring_to_utf8(szDatabasePath), err) || !db.summary_info(sum->info, err)) {
            return ERROR_OPEN_FAILED;
        }
    } else {
        return ERROR_INVALID_PARAMETER;
    }
    HandleObj sobj;
    sobj.kind = HandleKind::Summary;
    sobj.sum = std::move(sum);
    *phSummaryInfo = alloc_handle(std::move(sobj));
    return ERROR_SUCCESS;
}

extern "C" UINT WINAPI MsiSummaryInfoGetPropertyW(MSIHANDLE hSummaryInfo, UINT uiProperty, UINT* puiDataType,
                                                  INT* piValue, FILETIME*, LPWSTR szValueBuf, LPDWORD pcchValueBuf) {
    HandleObj obj;
    if (!get_handle(hSummaryInfo, obj) || obj.kind != HandleKind::Summary || !obj.sum) return ERROR_INVALID_HANDLE;
    const auto& info = obj.sum->info;
    std::string s;
    bool is_int = false;
    int iv = 0;
    switch (uiProperty) {
        case 2: s = info.title; break;
        case 3: s = info.subject; break;
        case 4: s = info.author; break;
        case 5: s = info.keywords; break;
        case 6: s = info.comments; break;
        case 7: s = info.template_val; break;
        case 9: s = info.revision_number; break;
        case 14: is_int = true; iv = info.page_count; break;
        case 15: is_int = true; iv = info.word_count; break;
        case 18: s = info.creating_app; break;
        default: if (puiDataType) *puiDataType = 0; return ERROR_SUCCESS;
    }
    if (is_int) {
        if (puiDataType) *puiDataType = 3; // VT_I4
        if (piValue) *piValue = iv;
        return ERROR_SUCCESS;
    }
    if (puiDataType) *puiDataType = 30; // VT_LPSTR
    return copy_wstr_out(s, szValueBuf, pcchValueBuf);
}

#endif // _WIN32
