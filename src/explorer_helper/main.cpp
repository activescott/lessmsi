#ifdef _WIN32
#include <lessmsi/nse_core.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <windows.h>
#include <shlobj.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::wstring get_self_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 4);
    return std::filesystem::path(buf).parent_path().wstring();
}

bool reg_set_str(HKEY root, const std::wstring& subkey, const wchar_t* name, const std::wstring& value) {
    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) return false;
    rc = RegSetValueExW(hkey, name, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(value.c_str()),
                        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hkey);
    return rc == ERROR_SUCCESS;
}

bool reg_set_dword(HKEY root, const std::wstring& subkey, const wchar_t* name, DWORD value) {
    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) return false;
    rc = RegSetValueExW(hkey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hkey);
    return rc == ERROR_SUCCESS;
}

bool reg_set_default_str(HKEY root, const std::wstring& subkey, const std::wstring& value,
                         const std::wstring& icon_path = L"") {
    if (!reg_set_str(root, subkey, nullptr, value)) return false;
    if (!icon_path.empty()) reg_set_str(root, subkey, L"Icon", icon_path);
    return true;
}

bool reg_delete_tree(HKEY root, const std::wstring& subkey) {
    LONG rc = RegDeleteTreeW(root, subkey.c_str());
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

std::wstring build_key_path(bool per_user, const std::wstring& file_class, const std::wstring& cmd_name) {
    std::wstring prefix = per_user ? L"Software\\Classes\\" : L"";
    return prefix + file_class + L"\\shell\\" + cmd_name;
}

bool register_shell_namespace(bool per_user, bool set_default_clsid) {
    HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
    std::wstring prefix = per_user ? L"Software\\Classes\\" : L"";
    std::wstring dir = get_self_dir();
    std::wstring nse_dll = dir + L"\\lessmsi-nse.dll";
    std::wstring gui_exe = dir + L"\\lessmsi-gui.exe";
    std::wstring icon_path = gui_exe + L",0";
    std::wstring clsid = lessmsi::utf8_to_wstring(lessmsi::kLessMsiNseClsidStr);
    std::wstring clsid_key = prefix + L"CLSID\\" + clsid;

    bool ok = reg_set_str(root, clsid_key, nullptr, L"LessMSI Virtual Package Folder") &&
              reg_set_str(root, clsid_key + L"\\InprocServer32", nullptr, nse_dll);
    if (!ok) return false;

    reg_set_str(root, clsid_key + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    reg_set_str(root, clsid_key + L"\\DefaultIcon", nullptr, icon_path);
    reg_set_dword(root, clsid_key + L"\\ShellFolder", L"Attributes",
                  SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_STORAGEANCESTOR | SFGAO_CANCOPY);
    reg_set_str(root, clsid_key + L"\\Implemented Categories\\{00021490-0000-0000-C000-000000000046}", nullptr, L"");

    std::wstring browse_cmd = L"rundll32.exe \"" + nse_dll + L"\",BrowsePackageW \"%1\"";
    const wchar_t* classes[] = {
        L"Msi.Package", L"SystemFileAssociations\\.msi",
        L".msm", L"SystemFileAssociations\\.msm",
        L".msp", L"SystemFileAssociations\\.msp"
    };
    for (const wchar_t* cls : classes) {
        std::wstring k = build_key_path(per_user, cls, L"LessMSIBrowse");
        reg_set_default_str(root, k, L"Browse as &Folder (LessMSI)", icon_path);
        reg_set_default_str(root, k + L"\\command", browse_cmd);
    }

    // Optional: associate .msi/.msm/.msp CLSID directly so Explorer browses them as folders natively
    if (set_default_clsid) {
        reg_set_str(root, prefix + L"Msi.Package\\CLSID", nullptr, clsid);
        reg_set_str(root, prefix + L".msm\\CLSID", nullptr, clsid);
        reg_set_str(root, prefix + L".msp\\CLSID", nullptr, clsid);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

bool unregister_shell_namespace(bool per_user) {
    HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
    std::wstring prefix = per_user ? L"Software\\Classes\\" : L"";
    std::wstring clsid = lessmsi::utf8_to_wstring(lessmsi::kLessMsiNseClsidStr);

    reg_delete_tree(root, prefix + L"CLSID\\" + clsid);
    reg_delete_tree(root, prefix + L"Msi.Package\\CLSID");
    reg_delete_tree(root, prefix + L".msm\\CLSID");
    reg_delete_tree(root, prefix + L".msp\\CLSID");
    const wchar_t* classes[] = {
        L"Msi.Package", L"SystemFileAssociations\\.msi",
        L".msm", L"SystemFileAssociations\\.msm",
        L".msp", L"SystemFileAssociations\\.msp"
    };
    for (const wchar_t* cls : classes) {
        reg_delete_tree(root, build_key_path(per_user, cls, L"LessMSIBrowse"));
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

bool register_msi_direct_handler(bool per_user) {
    HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
    std::wstring dir = get_self_dir();
    std::wstring exec_exe = dir + L"\\lessmsi-exec.exe";
    std::wstring ico = dir + L"\\lessmsi-gui.exe,0";

    // Take over Msi.Package open/install/uninstall verbs cleanly (reversible via uninstall-msi-handler)
    const std::wstring open_k = build_key_path(per_user, L"Msi.Package", L"open");
    const std::wstring inst_k = build_key_path(per_user, L"Msi.Package", L"install");
    const std::wstring unin_k = build_key_path(per_user, L"Msi.Package", L"uninstall");
    const std::wstring sfa_k  = build_key_path(per_user, L"SystemFileAssociations\\.msi", L"LessMSIDirectInstall");

    bool ok = reg_set_default_str(root, open_k, L"&Install (LessMSI Direct)", ico) &&
              reg_set_default_str(root, open_k + L"\\command", L"\"" + exec_exe + L"\" /i \"%1\"");
    if (!ok) return false;
    reg_set_default_str(root, inst_k, L"&Install (LessMSI Direct)", ico);
    reg_set_default_str(root, inst_k + L"\\command", L"\"" + exec_exe + L"\" /i \"%1\"");
    reg_set_default_str(root, unin_k, L"&Uninstall (LessMSI Direct)", ico);
    reg_set_default_str(root, unin_k + L"\\command", L"\"" + exec_exe + L"\" /x \"%1\"");
    reg_set_default_str(root, sfa_k, L"Direct &Install with LessMSI (No msiserver)", ico);
    reg_set_default_str(root, sfa_k + L"\\command", L"\"" + exec_exe + L"\" /i \"%1\"");

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

bool unregister_msi_direct_handler(bool per_user) {
    HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
    reg_delete_tree(root, build_key_path(per_user, L"Msi.Package", L"open"));
    reg_delete_tree(root, build_key_path(per_user, L"Msi.Package", L"install"));
    reg_delete_tree(root, build_key_path(per_user, L"Msi.Package", L"uninstall"));
    reg_delete_tree(root, build_key_path(per_user, L"SystemFileAssociations\\.msi", L"LessMSIDirectInstall"));
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

int usage(const std::string& err) {
    std::cout << "Manages Windows Explorer context menus, Shell Namespace Extension, and .msi Direct Installer handler for LessMSI " LESSMSI_VERSION_STRING ".\n\n"
              << "Usage:\n"
              << "  AddWindowsExplorerShortcut add|remove <commandName> <fileClass> [caption shellCommand] [--per-user|--all-users] [--icon path]\n"
              << "  AddWindowsExplorerShortcut install-nse [--per-user|--all-users] [--default-handler]\n"
              << "  AddWindowsExplorerShortcut uninstall-nse [--per-user|--all-users]\n"
              << "  AddWindowsExplorerShortcut install-msi-handler [--per-user|--all-users]\n"
              << "  AddWindowsExplorerShortcut uninstall-msi-handler [--per-user|--all-users]\n"
              << "  AddWindowsExplorerShortcut /install | /uninstall\n\n"
              << err << "\n";
    return 100;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    bool per_user = true;
    bool per_user_explicit = false;
    bool default_handler = false;
    std::wstring icon_path;
    std::vector<std::wstring> pos;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--per-user" || a == L"-u") {
            per_user = true;
            per_user_explicit = true;
        } else if (a == L"--all-users" || a == L"-m") {
            per_user = false;
            per_user_explicit = true;
        } else if (a == L"--default-handler") {
            default_handler = true;
        } else if (a == L"--icon" && i + 1 < argc) {
            icon_path = argv[++i];
        } else {
            pos.push_back(a);
        }
    }

    if (pos.empty()) return usage("Invalid argument.");

    if (pos[0] == L"install-nse") {
        if (!register_shell_namespace(per_user, default_handler)) {
            std::cerr << "Error: Failed to register LessMSI Shell Namespace Extension.\n";
            return -1;
        }
        std::cout << "Shell Namespace Extension registered.\n";
        return 0;
    }
    if (pos[0] == L"uninstall-nse") {
        unregister_shell_namespace(per_user);
        std::cout << "Shell Namespace Extension unregistered.\n";
        return 0;
    }
    if (pos[0] == L"install-msi-handler") {
        if (!register_msi_direct_handler(per_user)) {
            std::cerr << "Error: Failed to register .msi Direct Installer handler.\n";
            return -1;
        }
        std::cout << "LessMSI Direct Installer (.msi open/install/uninstall) handler registered.\n";
        return 0;
    }
    if (pos[0] == L"uninstall-msi-handler") {
        unregister_msi_direct_handler(per_user);
        std::cout << "LessMSI Direct Installer handler removed (restored Windows default).\n";
        return 0;
    }
    if (pos[0] == L"/install" || pos[0] == L"/uninstall") {
        bool install = (pos[0] == L"/install");
        std::wstring dir = get_self_dir();
        std::wstring cli = dir + L"\\lessmsi.exe";
        std::wstring gui = dir + L"\\lessmsi-gui.exe";
        std::wstring ico = gui + L",0";
        HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
        const wchar_t* classes[] = {
            L"Msi.Package", L"SystemFileAssociations\\.msi",
            L".msm", L"SystemFileAssociations\\.msm",
            L".msp", L"SystemFileAssociations\\.msp"
        };
        if (install) {
            for (const wchar_t* cls : classes) {
                std::wstring ke = build_key_path(per_user, cls, L"LessMSIExtract");
                reg_set_default_str(root, ke, L"Extract with &LessMSI", ico);
                reg_set_default_str(root, ke + L"\\command", L"\"" + cli + L"\" x \"%1\" \"%1_extracted\\\"");
                std::wstring ko = build_key_path(per_user, cls, L"LessMSIOpen");
                reg_set_default_str(root, ko, L"Open with LessMSI &GUI", ico);
                reg_set_default_str(root, ko + L"\\command", L"\"" + gui + L"\" \"%1\"");
            }
            register_shell_namespace(per_user, default_handler);
            std::cout << "Explorer context menus and Shell Namespace Extension installed.\n";
        } else {
            for (const wchar_t* cls : classes) {
                reg_delete_tree(root, build_key_path(per_user, cls, L"LessMSIExtract"));
                reg_delete_tree(root, build_key_path(per_user, cls, L"LessMSIOpen"));
            }
            unregister_shell_namespace(per_user);
            std::cout << "Explorer integration removed.\n";
        }
        return 0;
    }

    // Legacy add/remove syntax (defaults to HKCR if neither --per-user nor --all-users passed)
    if (!per_user_explicit) per_user = false;
    bool is_add = false;
    if (pos[0] == L"add") is_add = true;
    else if (pos[0] == L"remove") is_add = false;
    else return usage("Invalid argument. Expected 'add', 'remove', 'install-nse', or 'uninstall-nse'.");

    if (pos.size() < 2) return usage("Invalid argument. Expected a unique command name.");
    if (pos.size() < 3) return usage("Invalid argument. Expected a file class (e.g. Msi.Package or .msm).");

    std::wstring cmd_name = pos[1];
    std::wstring file_class = pos[2];
    HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
    std::wstring verb_key = build_key_path(per_user, file_class, cmd_name);

    std::vector<std::wstring> keys_to_touch = {verb_key};
    if (_wcsicmp(file_class.c_str(), L"Msi.Package") == 0) {
        keys_to_touch.push_back(build_key_path(per_user, L"SystemFileAssociations\\.msi", cmd_name));
    }

    if (is_add) {
        if (pos.size() < 5) return usage("Invalid argument. Expected caption and shellCommand.");
        std::wstring caption = pos[3];
        std::wstring shell_cmd = pos[4];
        bool any_ok = false;
        for (const auto& k : keys_to_touch) {
            bool ok = reg_set_default_str(root, k, caption, icon_path) &&
                      reg_set_default_str(root, k + L"\\command", shell_cmd);
            if (ok) any_ok = true;
        }
        if (!any_ok) {
            std::cerr << "Error: Failed to write Explorer context menu registry keys. Try --per-user or Run as Administrator.\n";
            return -1;
        }
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        std::cout << "Shortcut added.\n";
        return 0;
    } else {
        bool all_ok = true;
        for (const auto& k : keys_to_touch) {
            if (!reg_delete_tree(root, k)) all_ok = false;
        }
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        if (!all_ok) {
            std::cerr << "Error: Failed to remove one or more registry keys.\n";
            return -1;
        }
        std::cout << "Shortcut removed.\n";
        return 0;
    }
}
#else
int main() { return 0; }
#endif
