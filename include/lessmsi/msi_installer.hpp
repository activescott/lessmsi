#pragma once

#include <lessmsi/msi_db.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace lessmsi {

struct InstallOptions {
    // Explicit MSI property overrides (e.g. TARGETDIR, INSTALLDIR, ALLUSERS, ADDLOCAL)
    std::map<std::string, std::string> properties;
    bool per_user = false;            // If true, redirect HKLM->HKCU and ProgramFiles->%LocalAppData%\Programs
    bool run_custom_actions = true;   // Default true: execute standard EXE/script CustomActions natively
    bool portable_install = false;    // If true, write .reg sidecar & skip host registry/ARP/shortcuts/CAs
    bool dry_run = false;             // Plan only; do not write files/registry/shortcuts
    bool quiet = false;               // Suppress interactive prompts / console chatter
    bool continue_on_error = false;
    bool ignore_missing_cabs = false;
    std::string portable_root;        // Target root directory when portable_install=true (or TARGETDIR fallback)
    std::string log_file;             // Optional /l*v verbose log path
    std::string receipt_dir_override; // Optional override for receipt JSON storage (used by tests & portable mode)
    int num_threads = 0;

    std::function<void(const std::string&)> log_cb;
};

struct InstalledRegRecord {
    std::string root;       // HKLM / HKCU / HKCR / HKU
    std::string key;
    std::string value_name;
    bool key_created = false;
};

struct InstalledEnvRecord {
    std::string name;
    bool system_scope = true;
};

struct InstallReceipt {
    std::string product_code;
    std::string product_name;
    std::string product_version;
    std::string manufacturer;
    std::string package_path;
    std::string install_dir;
    std::string installed_at_utc;
    bool per_user = false;
    bool portable = false;
    std::vector<std::string> files;
    std::vector<std::string> directories;
    std::vector<std::string> shortcuts;
    std::vector<InstalledRegRecord> registry;
    std::vector<InstalledEnvRecord> env_vars;

    std::string to_json() const;
    static bool from_json(const std::string& json, InstallReceipt& out);
};

struct InstallResult {
    bool success = false;
    int msi_exit_code = 0; // Standard Windows Installer exit code (0, 1603, 1605, 1619, etc.)
    std::string product_code;
    std::string product_name;
    std::string product_version;
    std::string install_dir;
    std::string receipt_path;
    int files_installed = 0;
    int registry_written = 0;
    int shortcuts_created = 0;
    int env_written = 0;
    int ini_written = 0;
    int custom_actions_run = 0;
    int custom_actions_skipped = 0;
    std::vector<std::string> warnings;
    std::string fatal_error;
};

struct UninstallResult {
    bool success = false;
    int msi_exit_code = 0;
    std::string product_code;
    std::string product_name;
    int files_removed = 0;
    int shortcuts_removed = 0;
    int registry_removed = 0;
    int dirs_removed = 0;
    std::vector<std::string> warnings;
    std::string fatal_error;
};

class MsiDirectInstaller {
public:
    // Expand MSI formatted strings: [Property], [#FileKey], [%EnvVar], [~], [\x]
    static std::string format_string(const std::string& tmpl,
                                     const std::map<std::string, std::string>& props,
                                     const std::map<std::string, std::string>& file_paths = {});

    // Evaluate MSI Condition expression (AND, OR, NOT, =, <>, <, <=, >, >=, ~=, ~<>, ><, <<, >>, parens)
    static bool evaluate_condition(const std::string& expr,
                                   const std::map<std::string, std::string>& props);

    // Direct native install without Windows Installer Service (msiserver / msi.dll)
    static InstallResult install(const std::string& msi_path, const InstallOptions& options = {});

    // Direct native uninstall by {ProductCode} GUID or path to .msi
    static UninstallResult uninstall(const std::string& product_or_msi, const InstallOptions& options = {});

    // Administrative install / extract (msiexec /a equivalent)
    static InstallResult admin_extract(const std::string& msi_path,
                                       const std::string& target_dir,
                                       const InstallOptions& options = {});

    // Receipt management (used by /x, --list-installed, and lessmsi-msi.dll API shim)
    static std::string default_receipt_dir(bool per_user);
    static std::vector<InstallReceipt> list_installed(const std::string& receipt_dir_override = "");
    static bool find_receipt(const std::string& product_code,
                             InstallReceipt& out,
                             std::string& receipt_path_out,
                             const std::string& receipt_dir_override = "");
};

} // namespace lessmsi
