#ifdef _WIN32

#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_editor.hpp>
#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

enum ControlId {
    IDC_FILE_LABEL = 1001,
    IDC_FILE_EDIT,
    IDC_BROWSE_BTN,
    IDC_TAB_CTRL,
    IDC_STATUS_BAR,

    // Tab 0: Extract Files (Split-pane TreeView + sortable checkable ListView)
    IDC_FILES_SEARCH_LABEL,
    IDC_FILES_SEARCH_EDIT,
    IDC_FILES_TREE,
    IDC_FILES_LIST,
    IDC_SELECT_ALL_BTN,
    IDC_UNSELECT_ALL_BTN,
    IDC_EXTRACT_BTN,

    // Tab 1: Table Viewer
    IDC_TABLE_LABEL,
    IDC_TABLE_COMBO,
    IDC_TABLE_SEARCH_LABEL,
    IDC_TABLE_SEARCH_EDIT,
    IDC_TABLE_EXPORT_BTN,
    IDC_TABLE_LIST,

    // Tab 2: Summary
    IDC_SUMMARY_LIST,

    // Tab 3: Streams + Inline Hex/Text Preview
    IDC_STREAMS_LIST,
    IDC_STREAMS_PREVIEW,
    IDC_STREAM_SAVE_BTN,

    // Tab 4: Security & CustomAction Audit
    IDC_AUDIT_SUMMARY_EDIT,
    IDC_AUDIT_LIST,

    // Menu Commands
    IDM_FILE_OPEN = 2001,
    IDM_FILE_EXIT,
    IDM_EDIT_DARKMODE,
    IDM_EDIT_PREFS,
    IDM_TOOLS_REG_EXPORT,
    IDM_TOOLS_DUMP_CSV,
    IDM_TOOLS_DUMP_JSON,
    IDM_TOOLS_EXTRACT_BIN,
    IDM_TOOLS_VERIFY,
    IDM_TOOLS_PATCH_UAC,
    IDM_TOOLS_RECOMPRESS,
    IDM_HELP_ABOUT,
    IDM_MRU_BASE = 2100,

    WM_APP_PROGRESS = WM_APP + 10,
    WM_APP_EXTRACT_DONE = WM_APP + 11
};

struct ThemeColors {
    COLORREF bg;
    COLORREF surface;
    COLORREF text;
    COLORREF muted;
};

constexpr ThemeColors kLightTheme = {RGB(243, 243, 243), RGB(255, 255, 255), RGB(25, 25, 25), RGB(100, 100, 100)};
constexpr ThemeColors kDarkTheme  = {RGB(30, 30, 34),    RGB(40, 40, 46),    RGB(232, 232, 236), RGB(165, 165, 175)};

struct AppSettings {
    bool dark_mode = false;
    bool auto_extract_source_dir = false; // #94
    bool portable_mode = false;           // #137
    bool continue_on_error = false;       // #116
    bool ignore_missing_cabs = false;     // #175
    bool msiexec_layout = false;          // #290
    bool recursive_nested = false;
    std::vector<std::string> mru;
};

struct AppState {
    HINSTANCE hinst = nullptr;
    HWND hwnd = nullptr;
    HFONT hfont = nullptr;
    HFONT hmono = nullptr;
    HBRUSH hbr_bg = nullptr;
    HBRUSH hbr_surface = nullptr;

    HWND lbl_file = nullptr;
    HWND edt_file = nullptr;
    HWND btn_browse = nullptr;
    HWND tab = nullptr;
    HWND status = nullptr;

    // Tab 0 (Files)
    HWND lbl_fsearch = nullptr;
    HWND edt_fsearch = nullptr;
    HWND tv_dirs = nullptr;
    HWND lv_files = nullptr;
    HWND btn_sel_all = nullptr;
    HWND btn_unsel_all = nullptr;
    HWND btn_extract = nullptr;

    // Tab 1 (Tables)
    HWND lbl_table = nullptr;
    HWND cmb_table = nullptr;
    HWND lbl_tsearch = nullptr;
    HWND edt_tsearch = nullptr;
    HWND btn_export_csv = nullptr;
    HWND lv_table = nullptr;

    // Tab 2 (Summary)
    HWND lv_summary = nullptr;

    // Tab 3 (Streams + Preview)
    HWND lv_streams = nullptr;
    HWND edt_preview = nullptr;
    HWND btn_save_stream = nullptr;

    // Tab 4 (Audit)
    HWND edt_audit_summary = nullptr;
    HWND lv_audit = nullptr;

    AppSettings settings;
    std::unique_ptr<lessmsi::MsiDatabase> db;
    std::vector<lessmsi::MsiFileEntry> all_files;
    std::vector<size_t> visible_file_indices;
    std::map<HTREEITEM, std::string> tree_paths;
    std::string selected_tree_dir;
    int sort_col = 0;
    bool sort_asc = true;

    lessmsi::MsiTable current_table;
    std::vector<const lessmsi::CfbfEntry*> streams;

    std::atomic<bool> extracting{false};
    HWND dlg_progress = nullptr;
    HWND pb_progress = nullptr;
    HWND lbl_progress = nullptr;
};

static AppState g_app;

void apply_dwm_dark_titlebar(HWND hwnd, bool dark) {
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    using FnDwmSet = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto fn = reinterpret_cast<FnDwmSet>(GetProcAddress(dwm, "DwmSetWindowAttribute"));
    if (fn) {
        BOOL val = dark ? TRUE : FALSE;
        if (FAILED(fn(hwnd, 20, &val, sizeof(val)))) {
            fn(hwnd, 19, &val, sizeof(val));
        }
    }
    FreeLibrary(dwm);
}

std::wstring get_exe_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 4);
    return std::filesystem::path(buf).parent_path().wstring();
}

std::wstring get_settings_path(bool force_portable = false) {
    std::wstring local_ini = get_exe_dir() + L"\\lessmsi.ini";
    if (force_portable || GetFileAttributesW(local_ini.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return local_ini;
    }
    wchar_t appdata[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appdata))) {
        std::wstring dir = std::wstring(appdata) + L"\\LessMSI";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\lessmsi.ini";
    }
    return local_ini;
}

void load_settings() {
    std::wstring local_ini = get_exe_dir() + L"\\lessmsi.ini";
    g_app.settings.portable_mode = (GetFileAttributesW(local_ini.c_str()) != INVALID_FILE_ATTRIBUTES);
    std::wstring path = get_settings_path(g_app.settings.portable_mode);

    g_app.settings.dark_mode = GetPrivateProfileIntW(L"Settings", L"DarkMode", 0, path.c_str()) != 0;
    g_app.settings.auto_extract_source_dir = GetPrivateProfileIntW(L"Settings", L"AutoExtractSourceDir", 0, path.c_str()) != 0;
    g_app.settings.continue_on_error = GetPrivateProfileIntW(L"Settings", L"ContinueOnError", 0, path.c_str()) != 0;
    g_app.settings.ignore_missing_cabs = GetPrivateProfileIntW(L"Settings", L"IgnoreMissingCabs", 0, path.c_str()) != 0;
    g_app.settings.msiexec_layout = GetPrivateProfileIntW(L"Settings", L"MsiexecLayout", 0, path.c_str()) != 0;
    g_app.settings.recursive_nested = GetPrivateProfileIntW(L"Settings", L"RecursiveNested", 0, path.c_str()) != 0;

    g_app.settings.mru.clear();
    for (int i = 0; i < 8; ++i) {
        wchar_t key[16];
        swprintf(key, 16, L"File%d", i);
        wchar_t val[1024]{};
        DWORD len = GetPrivateProfileStringW(L"MRU", key, L"", val, 1024, path.c_str());
        if (len > 0) g_app.settings.mru.push_back(lessmsi::wstring_to_utf8(val));
    }
}

void save_settings() {
    std::wstring path = get_settings_path(g_app.settings.portable_mode);
    WritePrivateProfileStringW(L"Settings", L"DarkMode", g_app.settings.dark_mode ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Settings", L"AutoExtractSourceDir", g_app.settings.auto_extract_source_dir ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Settings", L"ContinueOnError", g_app.settings.continue_on_error ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Settings", L"IgnoreMissingCabs", g_app.settings.ignore_missing_cabs ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Settings", L"MsiexecLayout", g_app.settings.msiexec_layout ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"Settings", L"RecursiveNested", g_app.settings.recursive_nested ? L"1" : L"0", path.c_str());

    for (size_t i = 0; i < 8; ++i) {
        wchar_t key[16];
        swprintf(key, 16, L"File%u", static_cast<unsigned>(i));
        if (i < g_app.settings.mru.size()) {
            std::wstring w = lessmsi::utf8_to_wstring(g_app.settings.mru[i]);
            WritePrivateProfileStringW(L"MRU", key, w.c_str(), path.c_str());
        } else {
            WritePrivateProfileStringW(L"MRU", key, nullptr, path.c_str());
        }
    }
}

void set_status(const std::string& msg) {
    if (g_app.status) {
        std::wstring w = lessmsi::utf8_to_wstring(msg);
        SendMessageW(g_app.status, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
}

void rebuild_mru_menu() {
    HMENU menubar = GetMenu(g_app.hwnd);
    if (!menubar) return;
    HMENU file_menu = GetSubMenu(menubar, 0);
    if (!file_menu) return;
    int count = GetMenuItemCount(file_menu);
    for (int i = count - 1; i >= 0; --i) {
        UINT id = GetMenuItemID(file_menu, i);
        if (id >= IDM_MRU_BASE && id < IDM_MRU_BASE + 16) DeleteMenu(file_menu, i, MF_BYPOSITION);
    }
    int insert_pos = 1;
    for (size_t i = 0; i < g_app.settings.mru.size() && i < 8; ++i) {
        std::wstring label = L"&" + std::to_wstring(i + 1) + L" " + lessmsi::utf8_to_wstring(g_app.settings.mru[i]);
        InsertMenuW(file_menu, insert_pos++, MF_BYPOSITION | MF_STRING,
                    IDM_MRU_BASE + static_cast<UINT>(i), label.c_str());
    }
    DrawMenuBar(g_app.hwnd);
}

void add_mru(const std::string& path) {
    auto& m = g_app.settings.mru;
    m.erase(std::remove_if(m.begin(), m.end(), [&](const std::string& s) {
        return lessmsi::iequals_ascii(s, path);
    }), m.end());
    m.insert(m.begin(), path);
    if (m.size() > 8) m.resize(8);
    save_settings();
    rebuild_mru_menu();
}

void apply_theme() {
    const ThemeColors& th = g_app.settings.dark_mode ? kDarkTheme : kLightTheme;
    if (g_app.hbr_bg) DeleteObject(g_app.hbr_bg);
    if (g_app.hbr_surface) DeleteObject(g_app.hbr_surface);
    g_app.hbr_bg = CreateSolidBrush(th.bg);
    g_app.hbr_surface = CreateSolidBrush(th.surface);

    apply_dwm_dark_titlebar(g_app.hwnd, g_app.settings.dark_mode);
    const wchar_t* theme_name = g_app.settings.dark_mode ? L"DarkMode_Explorer" : L"Explorer";

    auto style_lv = [&](HWND lv) {
        if (!lv) return;
        ListView_SetBkColor(lv, th.surface);
        ListView_SetTextBkColor(lv, th.surface);
        ListView_SetTextColor(lv, th.text);
        SetWindowTheme(lv, theme_name, nullptr);
    };
    style_lv(g_app.lv_files);
    style_lv(g_app.lv_table);
    style_lv(g_app.lv_summary);
    style_lv(g_app.lv_streams);
    style_lv(g_app.lv_audit);

    if (g_app.tv_dirs) {
        TreeView_SetBkColor(g_app.tv_dirs, th.surface);
        TreeView_SetTextColor(g_app.tv_dirs, th.text);
        SetWindowTheme(g_app.tv_dirs, theme_name, nullptr);
    }

    HWND themed_ctrls[] = {
        g_app.btn_browse, g_app.btn_sel_all, g_app.btn_unsel_all, g_app.btn_extract,
        g_app.btn_export_csv, g_app.btn_save_stream, g_app.cmb_table
    };
    for (HWND h : themed_ctrls) {
        if (h) SetWindowTheme(h, theme_name, nullptr);
    }

    HMENU menubar = GetMenu(g_app.hwnd);
    if (menubar) {
        CheckMenuItem(menubar, IDM_EDIT_DARKMODE,
                      MF_BYCOMMAND | (g_app.settings.dark_mode ? MF_CHECKED : MF_UNCHECKED));
    }
    RedrawWindow(g_app.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}

void populate_directory_tree() {
    TreeView_DeleteAllItems(g_app.tv_dirs);
    g_app.tree_paths.clear();
    g_app.selected_tree_dir.clear();

    TVINSERTSTRUCTW root_ins{};
    root_ins.hParent = TVI_ROOT;
    root_ins.hInsertAfter = TVI_LAST;
    root_ins.item.mask = TVIF_TEXT;
    wchar_t root_txt[] = L"(All Files)";
    root_ins.item.pszText = root_txt;
    HTREEITEM root = TreeView_InsertItem(g_app.tv_dirs, &root_ins);
    g_app.tree_paths[root] = "";

    std::map<std::string, HTREEITEM> nodes;
    nodes[""] = root;

    auto ensure_node = [&](const std::string& full_dir) {
        if (full_dir.empty()) return;
        std::string cur;
        HTREEITEM parent = root;
        size_t pos = 0;
        while (pos < full_dir.size()) {
            size_t sl = full_dir.find('/', pos);
            std::string seg = (sl == std::string::npos) ? full_dir.substr(pos) : full_dir.substr(pos, sl - pos);
            if (!seg.empty()) {
                cur = cur.empty() ? seg : (cur + "/" + seg);
                auto it = nodes.find(cur);
                if (it == nodes.end()) {
                    std::wstring wseg = lessmsi::utf8_to_wstring(seg);
                    TVINSERTSTRUCTW ins{};
                    ins.hParent = parent;
                    ins.hInsertAfter = TVI_SORT;
                    ins.item.mask = TVIF_TEXT;
                    ins.item.pszText = const_cast<LPWSTR>(wseg.c_str());
                    HTREEITEM h = TreeView_InsertItem(g_app.tv_dirs, &ins);
                    nodes[cur] = h;
                    g_app.tree_paths[h] = cur;
                    parent = h;
                } else {
                    parent = it->second;
                }
            }
            if (sl == std::string::npos) break;
            pos = sl + 1;
        }
    };

    for (const auto& f : g_app.all_files) {
        ensure_node(f.relative_dir);
    }
    TreeView_Expand(g_app.tv_dirs, root, TVE_EXPAND);
    TreeView_SelectItem(g_app.tv_dirs, root);
}

void populate_files_list() {
    ListView_DeleteAllItems(g_app.lv_files);
    g_app.visible_file_indices.clear();

    wchar_t filter_buf[512]{};
    GetWindowTextW(g_app.edt_fsearch, filter_buf, 512);
    std::string filter = lessmsi::to_lower_ascii(lessmsi::wstring_to_utf8(filter_buf));

    for (size_t i = 0; i < g_app.all_files.size(); ++i) {
        const auto& f = g_app.all_files[i];
        if (!g_app.selected_tree_dir.empty()) {
            if (f.relative_dir != g_app.selected_tree_dir &&
                f.relative_dir.rfind(g_app.selected_tree_dir + "/", 0) != 0) {
                continue;
            }
        }
        if (!filter.empty()) {
            std::string hay = lessmsi::to_lower_ascii(f.long_name + " " + f.relative_dir + " " + f.file_key);
            if (hay.find(filter) == std::string::npos) continue;
        }
        g_app.visible_file_indices.push_back(i);
    }

    // Sort visible rows by selected column header
    std::sort(g_app.visible_file_indices.begin(), g_app.visible_file_indices.end(), [&](size_t ia, size_t ib) {
        const auto& a = g_app.all_files[ia];
        const auto& b = g_app.all_files[ib];
        int cmp = 0;
        switch (g_app.sort_col) {
            case 0: cmp = lessmsi::to_lower_ascii(a.long_name).compare(lessmsi::to_lower_ascii(b.long_name)); break;
            case 1: cmp = lessmsi::to_lower_ascii(a.relative_dir).compare(lessmsi::to_lower_ascii(b.relative_dir)); break;
            case 2: cmp = (a.file_size < b.file_size) ? -1 : ((a.file_size > b.file_size) ? 1 : 0); break;
            case 3: cmp = a.version.compare(b.version); break;
            case 4: cmp = a.file_key.compare(b.file_key); break;
            default: break;
        }
        return g_app.sort_asc ? (cmp < 0) : (cmp > 0);
    });

    int row = 0;
    for (size_t idx_file : g_app.visible_file_indices) {
        const auto& f = g_app.all_files[idx_file];
        std::wstring wname = lessmsi::utf8_to_wstring(f.long_name);
        std::wstring wdir  = lessmsi::utf8_to_wstring(f.relative_dir);
        std::wstring wsize = std::to_wstring(f.file_size);
        std::wstring wver  = lessmsi::utf8_to_wstring(f.version);
        std::wstring wkey  = lessmsi::utf8_to_wstring(f.file_key);

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = const_cast<LPWSTR>(wname.c_str());
        int idx = ListView_InsertItem(g_app.lv_files, &item);
        ListView_SetItemText(g_app.lv_files, idx, 1, const_cast<LPWSTR>(wdir.c_str()));
        ListView_SetItemText(g_app.lv_files, idx, 2, const_cast<LPWSTR>(wsize.c_str()));
        ListView_SetItemText(g_app.lv_files, idx, 3, const_cast<LPWSTR>(wver.c_str()));
        ListView_SetItemText(g_app.lv_files, idx, 4, const_cast<LPWSTR>(wkey.c_str()));
        ListView_SetCheckState(g_app.lv_files, idx, TRUE);
        ++row;
    }
}

void populate_table_view() {
    ListView_DeleteAllItems(g_app.lv_table);
    while (ListView_DeleteColumn(g_app.lv_table, 0)) {}
    if (!g_app.db) return;

    int sel = static_cast<int>(SendMessageW(g_app.cmb_table, CB_GETCURSEL, 0, 0));
    if (sel < 0) return;

    wchar_t tname_buf[256]{};
    SendMessageW(g_app.cmb_table, CB_GETLBTEXT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(tname_buf));
    std::string tname = lessmsi::wstring_to_utf8(tname_buf);

    std::string err;
    if (!g_app.db->read_table(tname, g_app.current_table, err)) {
        set_status("Error reading table '" + tname + "': " + err);
        return;
    }

    for (size_t c = 0; c < g_app.current_table.columns.size(); ++c) {
        std::wstring cname = lessmsi::utf8_to_wstring(g_app.current_table.columns[c].name);
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.cx = 160;
        col.pszText = const_cast<LPWSTR>(cname.c_str());
        ListView_InsertColumn(g_app.lv_table, static_cast<int>(c), &col);
    }

    wchar_t filter_buf[512]{};
    GetWindowTextW(g_app.edt_tsearch, filter_buf, 512);
    std::string filter = lessmsi::to_lower_ascii(lessmsi::wstring_to_utf8(filter_buf));

    int row_idx = 0;
    for (const auto& r : g_app.current_table.rows) {
        if (!filter.empty()) {
            bool matched = false;
            for (const auto& v : r) {
                if (lessmsi::to_lower_ascii(v.as_string()).find(filter) != std::string::npos) {
                    matched = true;
                    break;
                }
            }
            if (!matched) continue;
        }
        for (size_t c = 0; c < r.size(); ++c) {
            std::wstring wv = lessmsi::utf8_to_wstring(r[c].as_string());
            if (c == 0) {
                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = row_idx;
                item.pszText = const_cast<LPWSTR>(wv.c_str());
                ListView_InsertItem(g_app.lv_table, &item);
            } else {
                ListView_SetItemText(g_app.lv_table, row_idx, static_cast<int>(c), const_cast<LPWSTR>(wv.c_str()));
            }
        }
        ++row_idx;
    }
    set_status("Table '" + tname + "': " + std::to_string(row_idx) + " row(s) shown.");
}

void populate_summary_view() {
    ListView_DeleteAllItems(g_app.lv_summary);
    if (!g_app.db) return;
    int row = 0;
    auto add_kv = [&](const std::string& k, const std::string& v) {
        std::wstring wk = lessmsi::utf8_to_wstring(k);
        std::wstring wv = lessmsi::utf8_to_wstring(v);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = const_cast<LPWSTR>(wk.c_str());
        int idx = ListView_InsertItem(g_app.lv_summary, &item);
        ListView_SetItemText(g_app.lv_summary, idx, 1, const_cast<LPWSTR>(wv.c_str()));
        ++row;
    };
    std::string ver;
    if (g_app.db->get_version(ver)) add_kv("Package Version", ver);
    add_kv("Database Codepage", std::to_string(g_app.db->codepage()));
    lessmsi::SummaryInfo info;
    std::string serr;
    if (g_app.db->summary_info(info, serr)) {
        for (const auto& kv : info.all_properties) add_kv(kv.first, kv.second);
    }
}

void preview_selected_stream() {
    if (!g_app.db) return;
    int sel = ListView_GetNextItem(g_app.lv_streams, -1, LVNI_SELECTED);
    if (sel < 0 || static_cast<size_t>(sel) >= g_app.streams.size()) {
        SetWindowTextW(g_app.edt_preview, L"Select a stream above to inspect its text / hex preview.");
        return;
    }
    const auto* e = g_app.streams[static_cast<size_t>(sel)];
    std::vector<uint8_t> bytes;
    std::string err;
    if (!g_app.db->storage().read_stream(*e, bytes, err)) {
        SetWindowTextW(g_app.edt_preview, lessmsi::utf8_to_wstring("Preview error: " + err).c_str());
        return;
    }

    size_t max_show = std::min<size_t>(bytes.size(), 4096);
    size_t non_print = 0;
    for (size_t i = 0; i < max_show; ++i) {
        uint8_t b = bytes[i];
        if (b == 0 || (b < 0x20 && b != '\r' && b != '\n' && b != '\t')) ++non_print;
    }

    std::ostringstream oss;
    oss << "Stream: " << e->decoded_name << " (" << bytes.size() << " bytes)\r\n";
    if (max_show > 0 && non_print * 10 < max_show) {
        oss << "--- Text Preview ---\r\n";
        for (size_t i = 0; i < max_show; ++i) {
            if (bytes[i] == '\n' && (i == 0 || bytes[i - 1] != '\r')) oss << "\r\n";
            else oss << static_cast<char>(bytes[i]);
        }
    } else {
        oss << "--- Hex Preview (first " << std::min<size_t>(bytes.size(), 1024) << " bytes) ---\r\n";
        size_t hex_len = std::min<size_t>(bytes.size(), 1024);
        for (size_t off = 0; off < hex_len; off += 16) {
            char line[128];
            int p = std::snprintf(line, sizeof(line), "%08X  ", static_cast<unsigned>(off));
            for (size_t k = 0; k < 16; ++k) {
                if (off + k < hex_len) p += std::snprintf(line + p, sizeof(line) - static_cast<size_t>(p), "%02X ", bytes[off + k]);
                else p += std::snprintf(line + p, sizeof(line) - static_cast<size_t>(p), "   ");
            }
            p += std::snprintf(line + p, sizeof(line) - static_cast<size_t>(p), " |");
            for (size_t k = 0; k < 16 && off + k < hex_len; ++k) {
                uint8_t c = bytes[off + k];
                line[p++] = (c >= 32 && c < 127) ? static_cast<char>(c) : '.';
            }
            line[p++] = '|'; line[p++] = '\r'; line[p++] = '\n'; line[p] = '\0';
            oss << line;
        }
    }
    SetWindowTextW(g_app.edt_preview, lessmsi::utf8_to_wstring(oss.str()).c_str());
}

void populate_streams_view() {
    ListView_DeleteAllItems(g_app.lv_streams);
    g_app.streams.clear();
    SetWindowTextW(g_app.edt_preview, L"Select a stream above to inspect its text / hex preview.");
    if (!g_app.db) return;

    int row = 0;
    for (const auto* e : g_app.db->storage().list_all_streams()) {
        if (e->is_table) continue;
        g_app.streams.push_back(e);
        std::wstring wname = lessmsi::utf8_to_wstring(e->decoded_name);
        std::wstring wsize = std::to_wstring(e->size);
        std::wstring wtype = (e->parent_id == 0) ? L"Root Stream" : L"Substorage Stream";
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = const_cast<LPWSTR>(wname.c_str());
        int idx = ListView_InsertItem(g_app.lv_streams, &item);
        ListView_SetItemText(g_app.lv_streams, idx, 1, const_cast<LPWSTR>(wsize.c_str()));
        ListView_SetItemText(g_app.lv_streams, idx, 2, const_cast<LPWSTR>(wtype.c_str()));
        ++row;
    }
}

void populate_audit_view() {
    ListView_DeleteAllItems(g_app.lv_audit);
    if (!g_app.db) {
        SetWindowTextW(g_app.edt_audit_summary, L"");
        return;
    }
    auto rep = lessmsi::MsiInspector::audit(*g_app.db);
    std::ostringstream s;
    s << "Digital Signature: " << (rep.has_digital_signature ? "Present" : "None")
      << " (Certs: " << rep.digital_cert_count << ")   |   "
      << "MsiFileHash rows: " << rep.file_hash_count << "   |   "
      << "CustomActions: " << rep.custom_action_count
      << " (NoImpersonate/SYSTEM: " << rep.elevated_action_count
      << ", Scripts: " << rep.script_action_count << ")";
    SetWindowTextW(g_app.edt_audit_summary, lessmsi::utf8_to_wstring(s.str()).c_str());

    int row = 0;
    for (const auto& f : rep.custom_actions) {
        std::string flag_str;
        for (size_t i = 0; i < f.flags.size(); ++i) {
            if (i > 0) flag_str += ", ";
            flag_str += f.flags[i];
        }
        std::wstring wsev = lessmsi::utf8_to_wstring(f.severity);
        std::wstring wact = lessmsi::utf8_to_wstring(f.action);
        std::wstring wknd = lessmsi::utf8_to_wstring(f.kind_desc + " (" + std::to_string(f.type) + ")");
        std::wstring wflg = lessmsi::utf8_to_wstring(flag_str);
        std::wstring wsrc = lessmsi::utf8_to_wstring(f.source);
        std::wstring wtgt = lessmsi::utf8_to_wstring(f.target);

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = const_cast<LPWSTR>(wsev.c_str());
        int idx = ListView_InsertItem(g_app.lv_audit, &item);
        ListView_SetItemText(g_app.lv_audit, idx, 1, const_cast<LPWSTR>(wact.c_str()));
        ListView_SetItemText(g_app.lv_audit, idx, 2, const_cast<LPWSTR>(wknd.c_str()));
        ListView_SetItemText(g_app.lv_audit, idx, 3, const_cast<LPWSTR>(wflg.c_str()));
        ListView_SetItemText(g_app.lv_audit, idx, 4, const_cast<LPWSTR>(wsrc.c_str()));
        ListView_SetItemText(g_app.lv_audit, idx, 5, const_cast<LPWSTR>(wtgt.c_str()));
        ++row;
    }
}

void open_msi_file(const std::string& path) {
    SetWindowTextW(g_app.edt_file, lessmsi::utf8_to_wstring(path).c_str());
    g_app.db.reset();
    g_app.all_files.clear();
    TreeView_DeleteAllItems(g_app.tv_dirs);
    ListView_DeleteAllItems(g_app.lv_files);
    ListView_DeleteAllItems(g_app.lv_table);
    ListView_DeleteAllItems(g_app.lv_summary);
    ListView_DeleteAllItems(g_app.lv_streams);
    ListView_DeleteAllItems(g_app.lv_audit);
    SendMessageW(g_app.cmb_table, CB_RESETCONTENT, 0, 0);

    auto db = std::make_unique<lessmsi::MsiDatabase>();
    std::string err;
    if (!db->open(path, err)) {
        set_status("Error opening file: " + err);
        MessageBoxW(g_app.hwnd, lessmsi::utf8_to_wstring("Could not open MSI package:\n\n" + err).c_str(),
                    L"LessMSI Error", MB_OK | MB_ICONERROR);
        return;
    }
    g_app.db = std::move(db);
    add_mru(path);

    auto tables = g_app.db->table_names();
    tables.push_back("_Streams");
    tables.push_back("_Storages");
    for (const auto& t : tables) {
        std::wstring wt = lessmsi::utf8_to_wstring(t);
        SendMessageW(g_app.cmb_table, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wt.c_str()));
    }
    if (!tables.empty()) {
        SendMessageW(g_app.cmb_table, CB_SETCURSEL, 0, 0);
        populate_table_view();
    }
    populate_summary_view();
    populate_streams_view();
    populate_audit_view();

    if (!lessmsi::MsiExtractor::load_files(*g_app.db, g_app.all_files, err, g_app.settings.msiexec_layout)) {
        set_status("Directory/File error: " + err);
        MessageBoxW(g_app.hwnd,
                    lessmsi::utf8_to_wstring("Failed to load file listing from MSI:\n\n" + err).c_str(),
                    L"LessMSI — Invalid MSI Structure", MB_OK | MB_ICONERROR);
        return;
    }

    populate_directory_tree();
    populate_files_list();
    if (g_app.all_files.empty() && g_app.db->table_exists("Binary")) {
        set_status("Loaded '" + path + "' — 0 File rows (stub/wrapper MSI: Extract will fall back to _Binary streams).");
    } else {
        set_status("Loaded '" + path + "' — " + std::to_string(g_app.all_files.size()) + " file(s).");
    }
}

void browse_open_msi() {
    wchar_t file_buf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwnd;
    ofn.lpstrFilter = L"Windows Installer Packages (*.msi;*.msm;*.msp;*.mst)\0*.msi;*.msm;*.msp;*.mst\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = 4096;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) open_msi_file(lessmsi::wstring_to_utf8(file_buf));
}

std::string pick_output_folder(const wchar_t* title = L"Select output folder:") {
    BROWSEINFOW bi{};
    bi.hwndOwner = g_app.hwnd;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return {};
    wchar_t path_buf[MAX_PATH * 4]{};
    bool ok = SHGetPathFromIDListW(pidl, path_buf) != FALSE;
    CoTaskMemFree(pidl);
    return ok ? lessmsi::wstring_to_utf8(path_buf) : "";
}

std::string pick_save_file(const wchar_t* filter, const std::string& default_name) {
    wchar_t out_buf[4096]{};
    std::wstring def = lessmsi::utf8_to_wstring(default_name);
    wcsncpy(out_buf, def.c_str(), 4095);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = out_buf;
    ofn.nMaxFile = 4096;
    ofn.Flags = OFN_OVERWRITEPROMPT;
    return GetSaveFileNameW(&ofn) ? lessmsi::wstring_to_utf8(out_buf) : "";
}

void show_progress_window(bool show) {
    if (show && !g_app.dlg_progress) {
        g_app.dlg_progress = CreateWindowExW(
            WS_EX_DLGMODALFRAME, L"STATIC", L"Extracting...",
            WS_POPUP | WS_CAPTION | WS_VISIBLE,
            0, 0, 480, 130, g_app.hwnd, nullptr, g_app.hinst, nullptr);
        RECT rc{}, prc{};
        GetWindowRect(g_app.hwnd, &prc);
        GetWindowRect(g_app.dlg_progress, &rc);
        int x = prc.left + ((prc.right - prc.left) - (rc.right - rc.left)) / 2;
        int y = prc.top + ((prc.bottom - prc.top) - (rc.bottom - rc.top)) / 2;
        SetWindowPos(g_app.dlg_progress, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);

        g_app.lbl_progress = CreateWindowExW(0, L"STATIC", L"Initializing extraction...",
            WS_CHILD | WS_VISIBLE | SS_PATHELLIPSIS, 16, 16, 440, 22,
            g_app.dlg_progress, nullptr, g_app.hinst, nullptr);
        SendMessageW(g_app.lbl_progress, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.hfont), TRUE);

        g_app.pb_progress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr,
            WS_CHILD | WS_VISIBLE | PBS_SMOOTH, 16, 48, 440, 24,
            g_app.dlg_progress, nullptr, g_app.hinst, nullptr);
        SendMessageW(g_app.pb_progress, PBM_SETRANGE32, 0, 100);
        apply_dwm_dark_titlebar(g_app.dlg_progress, g_app.settings.dark_mode);
        EnableWindow(g_app.hwnd, FALSE);
    } else if (!show && g_app.dlg_progress) {
        EnableWindow(g_app.hwnd, TRUE);
        DestroyWindow(g_app.dlg_progress);
        g_app.dlg_progress = nullptr;
        g_app.pb_progress = nullptr;
        g_app.lbl_progress = nullptr;
        SetForegroundWindow(g_app.hwnd);
    }
}

void start_extraction() {
    if (!g_app.db || g_app.extracting.load()) return;

    std::vector<std::string> selected_keys;
    int item_count = ListView_GetItemCount(g_app.lv_files);
    bool all_checked = (static_cast<size_t>(item_count) == g_app.all_files.size());
    for (int i = 0; i < item_count; ++i) {
        if (ListView_GetCheckState(g_app.lv_files, i)) {
            if (static_cast<size_t>(i) < g_app.visible_file_indices.size()) {
                selected_keys.push_back(g_app.all_files[g_app.visible_file_indices[static_cast<size_t>(i)]].file_key);
            }
        } else {
            all_checked = false;
        }
    }

    if (!g_app.all_files.empty() && selected_keys.empty()) {
        MessageBoxW(g_app.hwnd, L"No files are selected for extraction.", L"LessMSI", MB_OK | MB_ICONINFORMATION);
        return;
    }

    std::string out_dir;
    if (g_app.settings.auto_extract_source_dir) {
        auto p = lessmsi::fs_path_from_utf8(g_app.db->path());
        out_dir = lessmsi::utf8_from_fs_path(p.parent_path() / p.stem());
    } else {
        out_dir = pick_output_folder(L"Select folder to extract files into:");
        if (out_dir.empty()) return;
    }

    g_app.extracting = true;
    show_progress_window(true);

    std::string msi_path = g_app.db->path();
    bool pass_filters = !all_checked && !g_app.all_files.empty();
    AppSettings snap = g_app.settings;

    std::thread([msi_path, out_dir, selected_keys, pass_filters, snap]() {
        lessmsi::ExtractionOptions opts;
        opts.mode = lessmsi::ExtractionMode::PreserveDirectories;
        if (pass_filters) opts.file_filters = selected_keys;
        opts.continue_on_error = snap.continue_on_error;
        opts.ignore_missing_cabs = snap.ignore_missing_cabs;
        opts.msiexec_layout = snap.msiexec_layout;
        opts.recursive = snap.recursive_nested;
        opts.num_threads = 0; // auto parallel folder decompression

        opts.progress_cb = [](const lessmsi::ExtractionProgressInfo& info) {
            auto* copy = new lessmsi::ExtractionProgressInfo(info);
            PostMessageW(g_app.hwnd, WM_APP_PROGRESS, 0, reinterpret_cast<LPARAM>(copy));
        };

        opts.error_cb = [](const std::string& fname, const std::string& err_msg) -> lessmsi::ErrorAction {
            std::wstring msg = lessmsi::utf8_to_wstring(
                "Error extracting '" + fname + "':\n" + err_msg +
                "\n\nYes = Continue (skip this file)\nNo = Ignore all further errors\nCancel = Abort extraction");
            int r = MessageBoxW(g_app.dlg_progress ? g_app.dlg_progress : g_app.hwnd,
                                msg.c_str(), L"Extraction Error", MB_YESNOCANCEL | MB_ICONWARNING);
            if (r == IDYES) return lessmsi::ErrorAction::Continue;
            if (r == IDNO)  return lessmsi::ErrorAction::IgnoreAll;
            return lessmsi::ErrorAction::Abort;
        };

        auto* res = new lessmsi::ExtractionResult(lessmsi::MsiExtractor::extract_file(msi_path, out_dir, opts));
        PostMessageW(g_app.hwnd, WM_APP_EXTRACT_DONE, 0, reinterpret_cast<LPARAM>(res));
    }).detach();
}

void run_explorer_integration(bool add, bool per_user) {
    std::wstring helper = get_exe_dir() + L"\\AddWindowsExplorerShortcut.exe";
    std::wstring cli_exe = get_exe_dir() + L"\\lessmsi.exe";
    std::wstring gui_exe = get_exe_dir() + L"\\lessmsi-gui.exe";
    std::wstring scope_flag = per_user ? L" --per-user" : L" --all-users";
    std::wstring verb = per_user ? L"open" : L"runas";

    struct Entry { const wchar_t* cmd_name; const wchar_t* cls; const wchar_t* caption; std::wstring shell_cmd; };
    std::vector<Entry> entries = {
        {L"LessMSIExtract", L"Msi.Package", L"Extract with &LessMSI",
         L"\\\"" + cli_exe + L"\\\" x \\\"%1\\\" \\\"%1_extracted\\\\\\\""},
        {L"LessMSIOpen", L"Msi.Package", L"Open with LessMSI &GUI",
         L"\\\"" + gui_exe + L"\\\" \\\"%1\\\""},
        {L"LessMSIExtract", L".msm", L"Extract with &LessMSI",
         L"\\\"" + cli_exe + L"\\\" x \\\"%1\\\" \\\"%1_extracted\\\\\\\""},
        {L"LessMSIOpen", L".msm", L"Open with LessMSI &GUI",
         L"\\\"" + gui_exe + L"\\\" \\\"%1\\\""}
    };
    for (const auto& e : entries) {
        std::wstring args = add
            ? (std::wstring(L"add ") + e.cmd_name + L" " + e.cls + L" \"" + e.caption + L"\" \"" + e.shell_cmd +
               L"\"" + scope_flag + L" --icon \"" + gui_exe + L",0\"")
            : (std::wstring(L"remove ") + e.cmd_name + L" " + e.cls + scope_flag);
        ShellExecuteW(g_app.hwnd, verb.c_str(), helper.c_str(), args.c_str(), nullptr, SW_HIDE);
    }
    MessageBoxW(g_app.hwnd,
                add ? L"Windows Explorer context menu entries have been registered for .msi and .msm files."
                    : L"Windows Explorer context menu entries have been removed.",
                L"LessMSI Explorer Integration", MB_OK | MB_ICONINFORMATION);
}

LRESULT CALLBACK prefs_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    static HWND chk_dark, chk_auto, chk_port, chk_cont, chk_cabs, chk_layout, chk_rec;
    switch (msg) {
        case WM_CREATE: {
            auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id) {
                HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h,
                                         hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), g_app.hinst, nullptr);
                SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.hfont), TRUE);
                return c;
            };
            chk_dark   = mk(L"BUTTON", L"Dark mode (Ctrl+D)", BS_AUTOCHECKBOX, 18, 16, 400, 24, 3001);
            chk_auto   = mk(L"BUTTON", L"Auto-extract directly to source directory (#94)", BS_AUTOCHECKBOX, 18, 44, 400, 24, 3002);
            chk_port   = mk(L"BUTTON", L"Portable mode — store lessmsi.ini beside EXE (#137)", BS_AUTOCHECKBOX, 18, 72, 400, 24, 3003);
            chk_cont   = mk(L"BUTTON", L"Continue on error without aborting (#116)", BS_AUTOCHECKBOX, 18, 100, 400, 24, 3004);
            chk_cabs   = mk(L"BUTTON", L"Ignore missing external CAB files (#175)", BS_AUTOCHECKBOX, 18, 128, 400, 24, 3005);
            chk_layout = mk(L"BUTTON", L"Use msiexec /a standard directory layout (#290)", BS_AUTOCHECKBOX, 18, 156, 400, 24, 3006);
            chk_rec    = mk(L"BUTTON", L"Recursively extract nested MSI/CAB payloads", BS_AUTOCHECKBOX, 18, 184, 400, 24, 3007);

            SendMessageW(chk_dark,   BM_SETCHECK, g_app.settings.dark_mode ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(chk_auto,   BM_SETCHECK, g_app.settings.auto_extract_source_dir ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(chk_port,   BM_SETCHECK, g_app.settings.portable_mode ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(chk_cont,   BM_SETCHECK, g_app.settings.continue_on_error ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(chk_cabs,   BM_SETCHECK, g_app.settings.ignore_missing_cabs ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(chk_layout, BM_SETCHECK, g_app.settings.msiexec_layout ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(chk_rec,    BM_SETCHECK, g_app.settings.recursive_nested ? BST_CHECKED : BST_UNCHECKED, 0);

            mk(L"BUTTON", L"Add Explorer Menu (Current User / Win11)", BS_PUSHBUTTON, 18, 222, 270, 30, 3010);
            mk(L"BUTTON", L"Remove Menu", BS_PUSHBUTTON, 298, 222, 120, 30, 3011);
            mk(L"BUTTON", L"OK", BS_DEFPUSHBUTTON, 238, 268, 85, 30, IDOK);
            mk(L"BUTTON", L"Cancel", BS_PUSHBUTTON, 333, 268, 85, 30, IDCANCEL);
            apply_dwm_dark_titlebar(hwnd, g_app.settings.dark_mode);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == 3010) { run_explorer_integration(true, true); return 0; }
            if (id == 3011) { run_explorer_integration(false, true); return 0; }
            if (id == IDOK) {
                bool layout_changed = (g_app.settings.msiexec_layout != (SendMessageW(chk_layout, BM_GETCHECK, 0, 0) == BST_CHECKED));
                g_app.settings.dark_mode = (SendMessageW(chk_dark, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_app.settings.auto_extract_source_dir = (SendMessageW(chk_auto, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_app.settings.portable_mode = (SendMessageW(chk_port, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_app.settings.continue_on_error = (SendMessageW(chk_cont, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_app.settings.ignore_missing_cabs = (SendMessageW(chk_cabs, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_app.settings.msiexec_layout = (SendMessageW(chk_layout, BM_GETCHECK, 0, 0) == BST_CHECKED);
                g_app.settings.recursive_nested = (SendMessageW(chk_rec, BM_GETCHECK, 0, 0) == BST_CHECKED);
                save_settings();
                apply_theme();
                if (layout_changed && g_app.db) {
                    std::string err;
                    if (lessmsi::MsiExtractor::load_files(*g_app.db, g_app.all_files, err, g_app.settings.msiexec_layout)) {
                        populate_directory_tree();
                        populate_files_list();
                    }
                }
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) { DestroyWindow(hwnd); return 0; }
            break;
        }
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_DESTROY:
            EnableWindow(g_app.hwnd, TRUE);
            SetForegroundWindow(g_app.hwnd);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void show_preferences_dialog() {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = prefs_wnd_proc;
        wc.hInstance = g_app.hinst;
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"LessMsiPrefsDlg";
        RegisterClassExW(&wc);
        reg = true;
    }
    RECT prc{};
    GetWindowRect(g_app.hwnd, &prc);
    int w = 450, h = 350;
    int x = prc.left + ((prc.right - prc.left) - w) / 2;
    int y = prc.top + ((prc.bottom - prc.top) - h) / 2;
    EnableWindow(g_app.hwnd, FALSE);
    CreateWindowExW(WS_EX_DLGMODALFRAME, L"LessMsiPrefsDlg", L"Preferences — LessMSI " LESSMSI_VERSION_STRING,
                    WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                    x, y, w, h, g_app.hwnd, nullptr, g_app.hinst, nullptr);
}

void update_tab_visibility() {
    int cur = TabCtrl_GetCurSel(g_app.tab);
    auto show = [](HWND h, bool v) { if (h) ShowWindow(h, v ? SW_SHOW : SW_HIDE); };

    show(g_app.lbl_fsearch, cur == 0);
    show(g_app.edt_fsearch, cur == 0);
    show(g_app.tv_dirs, cur == 0);
    show(g_app.lv_files, cur == 0);
    show(g_app.btn_sel_all, cur == 0);
    show(g_app.btn_unsel_all, cur == 0);
    show(g_app.btn_extract, cur == 0);

    show(g_app.lbl_table, cur == 1);
    show(g_app.cmb_table, cur == 1);
    show(g_app.lbl_tsearch, cur == 1);
    show(g_app.edt_tsearch, cur == 1);
    show(g_app.btn_export_csv, cur == 1);
    show(g_app.lv_table, cur == 1);

    show(g_app.lv_summary, cur == 2);

    show(g_app.lv_streams, cur == 3);
    show(g_app.edt_preview, cur == 3);
    show(g_app.btn_save_stream, cur == 3);

    show(g_app.edt_audit_summary, cur == 4);
    show(g_app.lv_audit, cur == 4);
}

void layout_controls(int cw, int ch) {
    if (cw < 200 || ch < 200) return;
    SendMessageW(g_app.status, WM_SIZE, 0, 0);
    RECT sbr{};
    GetWindowRect(g_app.status, &sbr);
    int sb_h = sbr.bottom - sbr.top;

    int pad = 12;
    MoveWindow(g_app.lbl_file, pad, 14, 42, 24, TRUE);
    MoveWindow(g_app.edt_file, pad + 46, 10, cw - pad * 2 - 46 - 46, 28, TRUE);
    MoveWindow(g_app.btn_browse, cw - pad - 40, 10, 40, 28, TRUE);

    int tab_top = 48;
    int tab_h = ch - tab_top - sb_h - pad;
    MoveWindow(g_app.tab, pad, tab_top, cw - pad * 2, tab_h, TRUE);

    RECT inner{pad, tab_top, cw - pad, tab_top + tab_h};
    TabCtrl_AdjustRect(g_app.tab, FALSE, &inner);
    int ix = inner.left + 8;
    int iy = inner.top + 8;
    int iw = (inner.right - inner.left) - 16;
    int ih = (inner.bottom - inner.top) - 16;

    // Tab 0: Split-pane TreeView (left 260px) + sortable ListView (right)
    MoveWindow(g_app.lbl_fsearch, ix, iy + 4, 54, 24, TRUE);
    MoveWindow(g_app.edt_fsearch, ix + 58, iy, iw - 58, 26, TRUE);
    int tree_w = std::min(260, iw / 3);
    int list_h = ih - 78;
    MoveWindow(g_app.tv_dirs, ix, iy + 34, tree_w, list_h, TRUE);
    MoveWindow(g_app.lv_files, ix + tree_w + 8, iy + 34, iw - tree_w - 8, list_h, TRUE);
    int btn_y = iy + ih - 34;
    MoveWindow(g_app.btn_sel_all, ix, btn_y, 110, 32, TRUE);
    MoveWindow(g_app.btn_unsel_all, ix + 118, btn_y, 118, 32, TRUE);
    MoveWindow(g_app.btn_extract, ix + iw - 140, btn_y, 140, 32, TRUE);

    // Tab 1: Table Viewer
    MoveWindow(g_app.lbl_table, ix, iy + 4, 46, 24, TRUE);
    MoveWindow(g_app.cmb_table, ix + 50, iy, 220, 260, TRUE);
    MoveWindow(g_app.lbl_tsearch, ix + 282, iy + 4, 54, 24, TRUE);
    MoveWindow(g_app.edt_tsearch, ix + 340, iy, std::max(100, iw - 340 - 118), 26, TRUE);
    MoveWindow(g_app.btn_export_csv, ix + iw - 110, iy, 110, 28, TRUE);
    MoveWindow(g_app.lv_table, ix, iy + 36, iw, ih - 36, TRUE);

    // Tab 2: Summary
    MoveWindow(g_app.lv_summary, ix, iy, iw, ih, TRUE);

    // Tab 3: Streams + Inline Preview Pane
    int top_h = (ih - 52) / 2;
    int bot_h = (ih - 52) - top_h;
    MoveWindow(g_app.lv_streams, ix, iy, iw, top_h, TRUE);
    MoveWindow(g_app.edt_preview, ix, iy + top_h + 8, iw, bot_h, TRUE);
    MoveWindow(g_app.btn_save_stream, ix + iw - 180, iy + ih - 34, 180, 32, TRUE);

    // Tab 4: Security Audit
    MoveWindow(g_app.edt_audit_summary, ix, iy, iw, 28, TRUE);
    MoveWindow(g_app.lv_audit, ix, iy + 36, iw, ih - 36, TRUE);
}

LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_app.hwnd = hwnd;
            DragAcceptFiles(hwnd, TRUE);

            HDC hdc = GetDC(hwnd);
            int lf_h = -MulDiv(10, GetDeviceCaps(hdc, LOGPIXELSY), 72);
            int mono_h = -MulDiv(9, GetDeviceCaps(hdc, LOGPIXELSY), 72);
            ReleaseDC(hwnd, hdc);
            g_app.hfont = CreateFontW(lf_h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            g_app.hmono = CreateFontW(mono_h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

            auto mk = [&](DWORD ex, const wchar_t* cls, const wchar_t* txt, DWORD style, int id) {
                HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                                         hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(id)), g_app.hinst, nullptr);
                SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.hfont), TRUE);
                return c;
            };

            g_app.lbl_file = mk(0, L"STATIC", L"File:", SS_LEFT, IDC_FILE_LABEL);
            g_app.edt_file = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | ES_READONLY, IDC_FILE_EDIT);
            g_app.btn_browse = mk(0, L"BUTTON", L"...", BS_PUSHBUTTON, IDC_BROWSE_BTN);
            g_app.tab = mk(0, WC_TABCONTROLW, L"", WS_CLIPSIBLINGS, IDC_TAB_CTRL);
            g_app.status = CreateWindowExW(0, STATUSCLASSNAMEW, nullptr, WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                                           0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<intptr_t>(IDC_STATUS_BAR)),
                                           g_app.hinst, nullptr);

            const wchar_t* tabs[] = {L"Extract Files", L"Table Viewer", L"Summary", L"Streams", L"Security Audit"};
            for (int i = 0; i < 5; ++i) {
                TCITEMW ti{};
                ti.mask = TCIF_TEXT;
                ti.pszText = const_cast<LPWSTR>(tabs[i]);
                TabCtrl_InsertItem(g_app.tab, i, &ti);
            }

            // Tab 0: Tree + Sortable Checkable Files List
            g_app.lbl_fsearch = mk(0, L"STATIC", L"Search:", SS_LEFT, IDC_FILES_SEARCH_LABEL);
            g_app.edt_fsearch = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL, IDC_FILES_SEARCH_EDIT);
            g_app.tv_dirs = mk(WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"",
                               TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS, IDC_FILES_TREE);
            g_app.lv_files = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS, IDC_FILES_LIST);
            ListView_SetExtendedListViewStyle(g_app.lv_files, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
            struct ColDef { const wchar_t* name; int w; };
            ColDef fcols[] = {{L"File Name", 220}, {L"Directory", 280}, {L"Size", 90}, {L"Version", 110}, {L"File Key", 160}};
            for (int i = 0; i < 5; ++i) {
                LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.cx = fcols[i].w; c.pszText = const_cast<LPWSTR>(fcols[i].name);
                ListView_InsertColumn(g_app.lv_files, i, &c);
            }
            g_app.btn_sel_all = mk(0, L"BUTTON", L"Select All", BS_PUSHBUTTON, IDC_SELECT_ALL_BTN);
            g_app.btn_unsel_all = mk(0, L"BUTTON", L"Select None", BS_PUSHBUTTON, IDC_UNSELECT_ALL_BTN);
            g_app.btn_extract = mk(0, L"BUTTON", L"Extract...", BS_DEFPUSHBUTTON, IDC_EXTRACT_BTN);

            // Tab 1: Table Viewer
            g_app.lbl_table = mk(0, L"STATIC", L"Table:", SS_LEFT, IDC_TABLE_LABEL);
            g_app.cmb_table = mk(0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IDC_TABLE_COMBO);
            g_app.lbl_tsearch = mk(0, L"STATIC", L"Filter:", SS_LEFT, IDC_TABLE_SEARCH_LABEL);
            g_app.edt_tsearch = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL, IDC_TABLE_SEARCH_EDIT);
            g_app.btn_export_csv = mk(0, L"BUTTON", L"Export CSV...", BS_PUSHBUTTON, IDC_TABLE_EXPORT_BTN);
            g_app.lv_table = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS, IDC_TABLE_LIST);
            ListView_SetExtendedListViewStyle(g_app.lv_table, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);

            // Tab 2: Summary
            g_app.lv_summary = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS, IDC_SUMMARY_LIST);
            ListView_SetExtendedListViewStyle(g_app.lv_summary, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
            ColDef scols[] = {{L"Property", 260}, {L"Value", 740}};
            for (int i = 0; i < 2; ++i) {
                LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.cx = scols[i].w; c.pszText = const_cast<LPWSTR>(scols[i].name);
                ListView_InsertColumn(g_app.lv_summary, i, &c);
            }

            // Tab 3: Streams + Inline Hex/Text Preview
            g_app.lv_streams = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL, IDC_STREAMS_LIST);
            ListView_SetExtendedListViewStyle(g_app.lv_streams, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
            ColDef rcols[] = {{L"Stream Name", 520}, {L"Size (Bytes)", 140}, {L"Location", 200}};
            for (int i = 0; i < 3; ++i) {
                LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.cx = rcols[i].w; c.pszText = const_cast<LPWSTR>(rcols[i].name);
                ListView_InsertColumn(g_app.lv_streams, i, &c);
            }
            g_app.edt_preview = mk(WS_EX_CLIENTEDGE, L"EDIT", L"Select a stream above to inspect its text / hex preview.",
                                   ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL | WS_VSCROLL | WS_HSCROLL,
                                   IDC_STREAMS_PREVIEW);
            SendMessageW(g_app.edt_preview, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.hmono), TRUE);
            g_app.btn_save_stream = mk(0, L"BUTTON", L"Save Selected Stream...", BS_PUSHBUTTON, IDC_STREAM_SAVE_BTN);

            // Tab 4: Security Audit
            g_app.edt_audit_summary = mk(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | ES_READONLY, IDC_AUDIT_SUMMARY_EDIT);
            g_app.lv_audit = mk(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SHOWSELALWAYS, IDC_AUDIT_LIST);
            ListView_SetExtendedListViewStyle(g_app.lv_audit, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
            ColDef acols[] = {{L"Severity", 80}, {L"Action", 180}, {L"Kind", 180}, {L"Flags", 210}, {L"Source", 150}, {L"Target", 240}};
            for (int i = 0; i < 6; ++i) {
                LVCOLUMNW c{}; c.mask = LVCF_TEXT | LVCF_WIDTH; c.cx = acols[i].w; c.pszText = const_cast<LPWSTR>(acols[i].name);
                ListView_InsertColumn(g_app.lv_audit, i, &c);
            }

            update_tab_visibility();
            rebuild_mru_menu();
            apply_theme();
            set_status("Ready — drop one or more .msi/.msm/.msp files onto this window or click '...' to open.");
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize.x = 860;
            mmi->ptMinTrackSize.y = 560;
            return 0;
        }

        case WM_SIZE:
            layout_controls(LOWORD(lp), HIWORD(lp));
            return 0;

        case WM_DROPFILES: {
            HDROP hdrop = reinterpret_cast<HDROP>(wp);
            UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
            if (count == 1) {
                wchar_t path[4096]{};
                if (DragQueryFileW(hdrop, 0, path, 4096) > 0) {
                    open_msi_file(lessmsi::wstring_to_utf8(path));
                }
            } else if (count > 1) {
                std::vector<std::string> batch;
                for (UINT i = 0; i < count; ++i) {
                    wchar_t path[4096]{};
                    if (DragQueryFileW(hdrop, i, path, 4096) > 0) {
                        batch.push_back(lessmsi::wstring_to_utf8(path));
                    }
                }
                std::wstring q = L"Batch-extract all " + std::to_wstring(batch.size()) +
                                 L" dropped packages into sibling folders?";
                if (MessageBoxW(hwnd, q.c_str(), L"LessMSI Batch Extraction", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    int ok_cnt = 0;
                    for (const auto& f : batch) {
                        auto p = lessmsi::fs_path_from_utf8(f);
                        std::string out_d = lessmsi::utf8_from_fs_path(p.parent_path() / p.stem());
                        lessmsi::ExtractionOptions opts;
                        opts.continue_on_error = g_app.settings.continue_on_error;
                        opts.ignore_missing_cabs = g_app.settings.ignore_missing_cabs;
                        opts.msiexec_layout = g_app.settings.msiexec_layout;
                        opts.recursive = g_app.settings.recursive_nested;
                        auto r = lessmsi::MsiExtractor::extract_file(f, out_d, opts);
                        if (r.success) ++ok_cnt;
                    }
                    set_status("Batch extracted " + std::to_string(ok_cnt) + "/" + std::to_string(batch.size()) + " package(s).");
                    MessageBoxW(hwnd, lessmsi::utf8_to_wstring("Batch extraction finished: " +
                                std::to_string(ok_cnt) + "/" + std::to_string(batch.size()) + " succeeded.").c_str(),
                                L"LessMSI Batch Complete", MB_OK | MB_ICONINFORMATION);
                } else if (!batch.empty()) {
                    open_msi_file(batch[0]);
                }
            }
            DragFinish(hdrop);
            return 0;
        }

        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, g_app.hbr_bg);
            return 1;
        }

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            const ThemeColors& th = g_app.settings.dark_mode ? kDarkTheme : kLightTheme;
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, th.text);
            SetBkColor(hdc, th.bg);
            return reinterpret_cast<INT_PTR>(g_app.hbr_bg);
        }

        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            const ThemeColors& th = g_app.settings.dark_mode ? kDarkTheme : kLightTheme;
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, th.text);
            SetBkColor(hdc, th.surface);
            return reinterpret_cast<INT_PTR>(g_app.hbr_surface);
        }

        case WM_NOTIFY: {
            auto* hdr = reinterpret_cast<NMHDR*>(lp);
            if (!hdr) return 0;
            if (hdr->idFrom == IDC_TAB_CTRL && hdr->code == TCN_SELCHANGE) {
                update_tab_visibility();
            } else if (hdr->idFrom == IDC_FILES_TREE && hdr->code == TVN_SELCHANGEDW) {
                auto* nmtv = reinterpret_cast<NMTREEVIEWW*>(lp);
                auto it = g_app.tree_paths.find(nmtv->itemNew.hItem);
                g_app.selected_tree_dir = (it != g_app.tree_paths.end()) ? it->second : "";
                populate_files_list();
            } else if (hdr->idFrom == IDC_FILES_LIST && hdr->code == LVN_COLUMNCLICK) {
                auto* nmlv = reinterpret_cast<NMLISTVIEW*>(lp);
                if (g_app.sort_col == nmlv->iSubItem) g_app.sort_asc = !g_app.sort_asc;
                else { g_app.sort_col = nmlv->iSubItem; g_app.sort_asc = true; }
                populate_files_list();
            } else if (hdr->idFrom == IDC_STREAMS_LIST && hdr->code == LVN_ITEMCHANGED) {
                preview_selected_stream();
            }
            return 0;
        }

        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);

            if (id == IDM_FILE_OPEN || id == IDC_BROWSE_BTN) {
                browse_open_msi();
            } else if (id == IDM_FILE_EXIT) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            } else if (id == IDM_EDIT_DARKMODE) {
                g_app.settings.dark_mode = !g_app.settings.dark_mode;
                save_settings();
                apply_theme();
            } else if (id == IDM_EDIT_PREFS) {
                show_preferences_dialog();
            } else if (id == IDM_TOOLS_REG_EXPORT && g_app.db) {
                std::string dest = pick_save_file(L"Registry Files (*.reg)\0*.reg\0All Files (*.*)\0*.*\0", "registry.reg");
                if (!dest.empty()) {
                    std::string reg = lessmsi::MsiInspector::export_registry_reg(*g_app.db, true);
                    std::string err;
                    if (lessmsi::write_file_long(dest, reinterpret_cast<const uint8_t*>(reg.data()), reg.size(), 0, 0, 0, err)) {
                        set_status("Exported Registry table to " + dest);
                        MessageBoxW(hwnd, L"Registry table exported to .reg successfully.", L"LessMSI", MB_OK | MB_ICONINFORMATION);
                    } else {
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Export Error", MB_OK | MB_ICONERROR);
                    }
                }
            } else if ((id == IDM_TOOLS_DUMP_CSV || id == IDM_TOOLS_DUMP_JSON) && g_app.db) {
                std::string out_dir = pick_output_folder(L"Select folder to dump all MSI tables:");
                if (!out_dir.empty()) {
                    int n = 0; std::string err;
                    bool ok = lessmsi::MsiInspector::dump_all_tables(*g_app.db, out_dir, id == IDM_TOOLS_DUMP_JSON, n, err);
                    if (ok) {
                        std::string msg = "Dumped " + std::to_string(n) + " tables to " + out_dir;
                        set_status(msg);
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(msg).c_str(), L"LessMSI", MB_OK | MB_ICONINFORMATION);
                    } else {
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Dump Error", MB_OK | MB_ICONERROR);
                    }
                }
            } else if (id == IDM_TOOLS_EXTRACT_BIN && g_app.db) {
                std::string out_dir = pick_output_folder(L"Select folder to extract Binary & Icon streams:");
                if (!out_dir.empty()) {
                    auto r = lessmsi::MsiExtractor::extract_binary_and_icons(*g_app.db, out_dir, g_app.settings.recursive_nested);
                    std::string msg = "Extracted " + std::to_string(r.files_extracted) + " Binary/Icon stream(s).";
                    set_status(msg);
                    MessageBoxW(hwnd, lessmsi::utf8_to_wstring(msg).c_str(), L"LessMSI", MB_OK | MB_ICONINFORMATION);
                }
            } else if (id == IDM_TOOLS_VERIFY && g_app.db) {
                set_status("Verifying package integrity...");
                auto vr = lessmsi::MsiExtractor::verify_integrity(*g_app.db, 0);
                std::string summary = lessmsi::MsiInspector::format_verify_result(vr, false);
                set_status(vr.success ? "Package integrity OK." : "Package integrity verification FAILED.");
                MessageBoxW(hwnd, lessmsi::utf8_to_wstring(summary).c_str(), L"LessMSI Integrity Check",
                            MB_OK | (vr.success ? MB_ICONINFORMATION : MB_ICONWARNING));
            } else if (id == IDM_TOOLS_PATCH_UAC && g_app.db) {
                std::string dest = pick_save_file(L"Windows Installer (*.msi)\0*.msi\0All Files (*.*)\0*.*\0", "patched-uac.msi");
                if (!dest.empty()) {
                    int n = 0; std::string err;
                    if (lessmsi::MsiEditor::patch_no_impersonate(g_app.db->path(), dest, n, err)) {
                        std::string msg = "Cleared NoImpersonate flag on " + std::to_string(n) + " CustomAction(s) -> " + dest;
                        set_status(msg);
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(msg).c_str(), L"LessMSI UAC Patch", MB_OK | MB_ICONINFORMATION);
                    } else {
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Patch Error", MB_OK | MB_ICONERROR);
                    }
                }
            } else if (id == IDM_TOOLS_RECOMPRESS && g_app.db) {
                std::string dest = pick_save_file(L"Windows Installer (*.msi)\0*.msi\0All Files (*.*)\0*.*\0", "recompressed.msi");
                if (!dest.empty()) {
                    uint64_t old_sz = 0, new_sz = 0; std::string err;
                    if (lessmsi::MsiEditor::recompress(g_app.db->path(), dest, old_sz, new_sz, err)) {
                        std::string msg = "Recompressed MSI: " + std::to_string(old_sz) + " -> " + std::to_string(new_sz) + " bytes.";
                        set_status(msg);
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(msg).c_str(), L"LessMSI Recompress", MB_OK | MB_ICONINFORMATION);
                    } else {
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Recompress Error", MB_OK | MB_ICONERROR);
                    }
                }
            } else if (id == IDM_HELP_ABOUT) {
                MessageBoxW(hwnd,
                    L"LessMSI " LESSMSI_VERSION_STRING L" (Native C/C++ Edition)\n\n"
                    L"Zero-dependency native Win32 viewer, auditor, editor, and extractor for .msi, .msm, .msp, and .mst packages.\n"
                    L"No .NET Framework or external DLLs required.\n\n"
                    L"Contributors (#43):\n"
                    L"• Scott Willeke (Original Creator)\n"
                    L"• Upstream activescott/lessmsi Contributors\n"
                    L"• testednation Native C/C++ Edition Contributors\n\n"
                    L"Project: https://github.com/testednation/lessmsi",
                    L"About LessMSI", MB_OK | MB_ICONINFORMATION);
            } else if (id >= IDM_MRU_BASE && id < IDM_MRU_BASE + 8) {
                size_t idx = static_cast<size_t>(id - IDM_MRU_BASE);
                if (idx < g_app.settings.mru.size()) open_msi_file(g_app.settings.mru[idx]);
            } else if (id == IDC_SELECT_ALL_BTN || id == IDC_UNSELECT_ALL_BTN) {
                BOOL chk = (id == IDC_SELECT_ALL_BTN) ? TRUE : FALSE;
                int n = ListView_GetItemCount(g_app.lv_files);
                for (int i = 0; i < n; ++i) ListView_SetCheckState(g_app.lv_files, i, chk);
            } else if (id == IDC_EXTRACT_BTN) {
                start_extraction();
            } else if (id == IDC_FILES_SEARCH_EDIT && code == EN_CHANGE) {
                populate_files_list();
            } else if (id == IDC_TABLE_COMBO && code == CBN_SELCHANGE) {
                populate_table_view();
            } else if (id == IDC_TABLE_SEARCH_EDIT && code == EN_CHANGE) {
                populate_table_view();
            } else if (id == IDC_TABLE_EXPORT_BTN && g_app.db) {
                std::string dest = pick_save_file(L"CSV Files (*.csv)\0*.csv\0All Files (*.*)\0*.*\0", g_app.current_table.name + ".csv");
                if (!dest.empty()) {
                    std::string csv = g_app.current_table.to_csv();
                    std::string err;
                    if (lessmsi::write_file_long(dest, reinterpret_cast<const uint8_t*>(csv.data()), csv.size(), 0, 0, 0, err)) {
                        set_status("Exported table CSV successfully.");
                    } else {
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Export Error", MB_OK | MB_ICONERROR);
                    }
                }
            } else if (id == IDC_STREAM_SAVE_BTN && g_app.db) {
                int sel = ListView_GetNextItem(g_app.lv_streams, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < g_app.streams.size()) {
                    const auto* e = g_app.streams[static_cast<size_t>(sel)];
                    std::vector<uint8_t> bytes;
                    std::string err;
                    if (!g_app.db->storage().read_stream(*e, bytes, err)) {
                        MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Stream Error", MB_OK | MB_ICONERROR);
                        return 0;
                    }
                    std::string dest = pick_save_file(L"All Files (*.*)\0*.*\0",
                                                      lessmsi::MsiExtractor::sanitize_binary_stream_name(e->decoded_name));
                    if (!dest.empty()) {
                        if (lessmsi::write_file_long(dest, bytes.data(), bytes.size(), 0, 0, 0, err)) {
                            set_status("Saved stream '" + e->decoded_name + "'.");
                        } else {
                            MessageBoxW(hwnd, lessmsi::utf8_to_wstring(err).c_str(), L"Save Error", MB_OK | MB_ICONERROR);
                        }
                    }
                }
            }
            return 0;
        }

        case WM_APP_PROGRESS: {
            std::unique_ptr<lessmsi::ExtractionProgressInfo> info(reinterpret_cast<lessmsi::ExtractionProgressInfo*>(lp));
            if (g_app.dlg_progress && info) {
                int total = std::max(1, info->total_files);
                int cur = std::clamp(info->files_extracted, 0, total);
                SendMessageW(g_app.pb_progress, PBM_SETRANGE32, 0, total);
                SendMessageW(g_app.pb_progress, PBM_SETPOS, cur, 0);
                std::wstring txt = L"Extracting (" + std::to_wstring(cur) + L"/" + std::to_wstring(total) +
                                   L"): " + lessmsi::utf8_to_wstring(info->current_file);
                SetWindowTextW(g_app.lbl_progress, txt.c_str());
            }
            return 0;
        }

        case WM_APP_EXTRACT_DONE: {
            std::unique_ptr<lessmsi::ExtractionResult> res(reinterpret_cast<lessmsi::ExtractionResult*>(lp));
            g_app.extracting = false;
            show_progress_window(false);
            if (res) {
                if (!res->success) {
                    set_status("Extraction failed: " + res->fatal_error);
                    MessageBoxW(hwnd, lessmsi::utf8_to_wstring("Extraction failed:\n\n" + res->fatal_error).c_str(),
                                L"LessMSI Extraction Error", MB_OK | MB_ICONERROR);
                } else if (!res->errors.empty()) {
                    set_status("Extracted " + std::to_string(res->files_extracted) + " file(s) with " +
                               std::to_string(res->errors.size()) + " skipped error(s).");
                    std::string summary = "Extracted " + std::to_string(res->files_extracted) +
                                          " file(s), with " + std::to_string(res->errors.size()) + " error(s):\n\n";
                    for (size_t i = 0; i < res->errors.size() && i < 10; ++i) summary += "• " + res->errors[i] + "\n";
                    MessageBoxW(hwnd, lessmsi::utf8_to_wstring(summary).c_str(),
                                L"Extraction Completed with Warnings", MB_OK | MB_ICONWARNING);
                } else {
                    std::string msg = "Extracted " + std::to_string(res->files_extracted) + " file(s)";
                    if (res->used_binary_fallback) msg += " (from _Binary table)";
                    if (res->nested_extracted > 0) msg += " + " + std::to_string(res->nested_extracted) + " nested";
                    msg += ".";
                    set_status(msg);
                    MessageBoxW(hwnd, lessmsi::utf8_to_wstring(msg).c_str(), L"LessMSI", MB_OK | MB_ICONINFORMATION);
                }
            }
            return 0;
        }

        case WM_DESTROY:
            if (g_app.hfont) DeleteObject(g_app.hfont);
            if (g_app.hmono) DeleteObject(g_app.hmono);
            if (g_app.hbr_bg) DeleteObject(g_app.hbr_bg);
            if (g_app.hbr_surface) DeleteObject(g_app.hbr_surface);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int ncmdshow) {
    g_app.hinst = hinst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);

    load_settings();

    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    std::string initial_file;
    if (wargv) {
        for (int i = 1; i < wargc; ++i) {
            std::wstring a = wargv[i];
            if (a == L"--portable") g_app.settings.portable_mode = true;
            else if (initial_file.empty()) initial_file = lessmsi::wstring_to_utf8(a);
        }
        LocalFree(wargv);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"LessMsiNativeMainWindow";
    RegisterClassExW(&wc);

    HMENU menubar = CreateMenu();
    HMENU file_menu = CreatePopupMenu();
    AppendMenuW(file_menu, MF_STRING, IDM_FILE_OPEN, L"&Open...\tCtrl+O");
    AppendMenuW(file_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file_menu, MF_STRING, IDM_FILE_EXIT, L"E&xit");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(file_menu), L"&File");

    HMENU edit_menu = CreatePopupMenu();
    AppendMenuW(edit_menu, MF_STRING, IDM_EDIT_DARKMODE, L"&Dark Mode\tCtrl+D");
    AppendMenuW(edit_menu, MF_STRING, IDM_EDIT_PREFS, L"&Preferences...\tCtrl+,");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(edit_menu), L"&Edit");

    HMENU tools_menu = CreatePopupMenu();
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_REG_EXPORT, L"Export &Registry (.reg)...");
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_DUMP_CSV, L"Dump All Tables (&CSV)...");
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_DUMP_JSON, L"Dump All Tables (&JSON)...");
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_EXTRACT_BIN, L"Extract &Binary && Icon Streams...");
    AppendMenuW(tools_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_VERIFY, L"&Verify Package Integrity (SHA-256 / MD5)...");
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_PATCH_UAC, L"&Patch NoImpersonate (UAC Fix)...");
    AppendMenuW(tools_menu, MF_STRING, IDM_TOOLS_RECOMPRESS, L"Re&compress MSI...");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(tools_menu), L"&Tools");

    HMENU help_menu = CreatePopupMenu();
    AppendMenuW(help_menu, MF_STRING, IDM_HELP_ABOUT, L"&About LessMSI...");
    AppendMenuW(menubar, MF_POPUP, reinterpret_cast<UINT_PTR>(help_menu), L"&Help");

    HWND hwnd = CreateWindowExW(
        0, L"LessMsiNativeMainWindow", L"LessMSI " LESSMSI_VERSION_STRING,
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1140, 780,
        nullptr, menubar, hinst, nullptr);

    ShowWindow(hwnd, ncmdshow);
    UpdateWindow(hwnd);

    if (!initial_file.empty()) open_msi_file(initial_file);

    ACCEL accels[] = {
        {FCONTROL | FVIRTKEY, 'O', IDM_FILE_OPEN},
        {FCONTROL | FVIRTKEY, 'D', IDM_EDIT_DARKMODE},
        {FCONTROL | FVIRTKEY, VK_OEM_COMMA, IDM_EDIT_PREFS}
    };
    HACCEL haccel = CreateAcceleratorTableW(accels, 3);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!TranslateAcceleratorW(hwnd, haccel, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    DestroyAcceleratorTable(haccel);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

#endif
