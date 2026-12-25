#ifdef _WIN32
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <windows.h>
#include <shlobj.h>

#include <iostream>
#include <string>
#include <vector>

namespace {

bool reg_set_default_str(HKEY root, const std::wstring& subkey, const std::wstring& value,
                         const std::wstring& icon_path = L"") {
    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) return false;
    rc = RegSetValueExW(hkey, nullptr, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(value.c_str()),
                        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (rc == ERROR_SUCCESS && !icon_path.empty()) {
        RegSetValueExW(hkey, L"Icon", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(icon_path.c_str()),
                       static_cast<DWORD>((icon_path.size() + 1) * sizeof(wchar_t)));
    }
    RegCloseKey(hkey);
    return rc == ERROR_SUCCESS;
}

bool reg_delete_tree(HKEY root, const std::wstring& subkey) {
    LONG rc = RegDeleteTreeW(root, subkey.c_str());
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

std::wstring build_key_path(bool per_user, const std::wstring& file_class, const std::wstring& cmd_name) {
    std::wstring prefix = per_user ? L"Software\\Classes\\" : L"";
    return prefix + file_class + L"\\shell\\" + cmd_name;
}

int usage(const std::string& err) {
    std::cout << "Adds or removes Windows Explorer context menu items for LessMSI " LESSMSI_VERSION_STRING ".\n\n"
              << "Usage:\n"
              << "  AddWindowsExplorerShortcut add|remove <commandName> <fileClass> [caption shellCommand] [--per-user|--all-users] [--icon path]\n\n"
              << "Fixes #214 (Windows 11 / non-admin): supports --per-user (HKCU\\Software\\Classes) and notifies Explorer immediately.\n\n"
              << err << "\n";
    return 100;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    bool per_user = false;
    std::wstring icon_path;
    std::vector<std::wstring> pos;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--per-user" || a == L"-u") {
            per_user = true;
        } else if (a == L"--all-users" || a == L"-m") {
            per_user = false;
        } else if (a == L"--icon" && i + 1 < argc) {
            icon_path = argv[++i];
        } else {
            pos.push_back(a);
        }
    }

    if (pos.empty()) return usage("Invalid argument. Expected 'add' or 'remove'.");
    bool is_add = false;
    if (pos[0] == L"add") is_add = true;
    else if (pos[0] == L"remove") is_add = false;
    else return usage("Invalid argument. Expected 'add' or 'remove'.");

    if (pos.size() < 2) return usage("Invalid argument. Expected a unique command name.");
    if (pos.size() < 3) return usage("Invalid argument. Expected a file class (e.g. Msi.Package or .msm).");

    std::wstring cmd_name = pos[1];
    std::wstring file_class = pos[2];

    HKEY root = per_user ? HKEY_CURRENT_USER : HKEY_CLASSES_ROOT;
    std::wstring verb_key = build_key_path(per_user, file_class, cmd_name);

    // Also register under SystemFileAssociations\.msi when Msi.Package is targeted so Windows 11 Explorer picks it up (#214)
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
