#include <lessmsi/msi_installer.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

void show_usage() {
    std::cout <<
        "LessMSI Direct Installer " LESSMSI_VERSION_STRING " (msiexec.exe drop-in replacement)\n"
        "Installs, uninstalls, repairs, and extracts .msi/.msm packages directly without msiserver / msi.dll.\n\n"
        "Standard msiexec-Compatible Usage:\n"
        "  lessmsi-exec /i <package.msi> [PROPERTY=VALUE ...] [/qn|/qb|/passive] [/norestart] [/l*v <log>]\n"
        "  lessmsi-exec /x <package.msi | {ProductCode}> [/qn] [/l*v <log>]\n"
        "  lessmsi-exec /a <package.msi> [TARGETDIR=<dir>] [/qn]\n"
        "  lessmsi-exec /f[p|o|e|d|c|a|u|m|s|v] <package.msi> [PROPERTY=VALUE ...]\n\n"
        "LessMSI Direct Installer Options:\n"
        "  --per-user                 Redirect HKLM->HKCU and Program Files->%LocalAppData%\\Programs (no admin)\n"
        "  --no-custom-actions        Skip EXE/script CustomActions (default: run natively)\n"
        "  --portable-install <dir>   Sandboxed install into <dir> with .reg sidecar (no host registry changes)\n"
        "  --dry-run                  Simulate install/uninstall without writing to disk or registry\n"
        "  --receipt-dir <dir>        Override install receipt directory\n"
        "  --via-service              Dispatch install/uninstall through LessMSIService named-pipe queue (Windows)\n"
        "  --list-installed           List all packages installed via LessMSI Direct Installer\n"
        "  --continue-on-error        Continue on non-fatal extraction errors\n"
        "  --ignore-missing-cabs      Skip missing external CAB files\n"
        "  --version / -V             Print version\n\n"
        "Exit codes follow Windows Installer conventions (0=OK, 1603=Error, 1605=Unknown Product, 1619=Open Failed, 1639=Invalid Args).\n";
}

#ifdef _WIN32
int dispatch_via_service(const std::string& command_payload) {
    HANDLE hpipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 10; ++attempt) {
        hpipe = CreateFileW(L"\\\\.\\pipe\\LessMSIService", GENERIC_READ | GENERIC_WRITE,
                            0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (hpipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(L"\\\\.\\pipe\\LessMSIService", 5000);
        } else {
            break;
        }
    }
    if (hpipe == INVALID_HANDLE_VALUE) {
        std::cerr << "Error: Could not connect to LessMSIService (\\\\.\\pipe\\LessMSIService). "
                  << "Install/start it with 'lessmsi-service.exe --install-service --start-service' or run without --via-service.\n";
        return 1601; // ERROR_INSTALL_SERVICE_FAILURE
    }
    std::string req = command_payload + "\n";
    DWORD written = 0;
    WriteFile(hpipe, req.data(), static_cast<DWORD>(req.size()), &written, nullptr);

    std::string resp;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(hpipe, buf, sizeof(buf) - 1, &got, nullptr) && got > 0) {
        buf[got] = '\0';
        resp += buf;
    }
    CloseHandle(hpipe);
    std::cout << resp;

    // Parse final "EXIT:<code>" line if present
    auto pos = resp.rfind("EXIT:");
    if (pos != std::string::npos) {
        return std::atoi(resp.c_str() + pos + 5);
    }
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 1; i < wargc; ++i) args.push_back(lessmsi::wstring_to_utf8(wargv[i]));
        LocalFree(wargv);
    } else {
        for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    }
#else
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
#endif

    if (args.empty()) {
        show_usage();
        return 0;
    }

    enum class Action { None, Install, Uninstall, Admin, Repair, ListInstalled };
    Action action = Action::None;
    std::string target;
    lessmsi::InstallOptions opts;
    bool via_service = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        std::string al = lessmsi::to_lower_ascii(a);

        if (al == "/?" || al == "/h" || al == "-h" || al == "--help") {
            show_usage();
            return 0;
        }
        if (al == "--version" || al == "-v") {
            std::cout << "lessmsi-exec " LESSMSI_VERSION_STRING "\n";
            return 0;
        }
        if (al == "--list-installed") {
            action = Action::ListInstalled;
            continue;
        }
        if (al == "/i" || al == "-i" || al == "/package" || al == "--install") {
            action = Action::Install;
            if (i + 1 < args.size() && args[i + 1].find('=') == std::string::npos) target = args[++i];
            continue;
        }
        if (al == "/x" || al == "-x" || al == "/uninstall" || al == "--uninstall") {
            action = Action::Uninstall;
            if (i + 1 < args.size() && args[i + 1].find('=') == std::string::npos) target = args[++i];
            continue;
        }
        if (al == "/a" || al == "-a" || al == "--admin") {
            action = Action::Admin;
            if (i + 1 < args.size() && args[i + 1].find('=') == std::string::npos) target = args[++i];
            continue;
        }
        if ((al.size() >= 2 && (al[0] == '/' || al[0] == '-') && al[1] == 'f') || al == "--repair") {
            action = Action::Repair;
            if (i + 1 < args.size() && args[i + 1].find('=') == std::string::npos) target = args[++i];
            continue;
        }
        if (al == "/q" || al == "-q" || al == "/qn" || al == "-qn" || al == "/qb" || al == "/qb!" ||
            al == "/qr" || al == "/qf" || al == "/quiet" || al == "--quiet" || al == "/passive") {
            opts.quiet = true;
            continue;
        }
        if (al == "/norestart" || al == "-norestart" || al == "/promptrestart" || al == "/forcerestart") {
            continue;
        }
        if ((al.size() >= 2 && (al[0] == '/' || al[0] == '-') && al[1] == 'l') || al == "--log") {
            if (i + 1 < args.size()) opts.log_file = args[++i];
            continue;
        }
        if (al == "--per-user" || al == "--no-admin") {
            opts.per_user = true;
            continue;
        }
        if (al == "--no-custom-actions" || al == "--skip-custom-actions") {
            opts.run_custom_actions = false;
            continue;
        }
        if (al == "--run-custom-actions") {
            opts.run_custom_actions = true;
            continue;
        }
        if (al == "--portable-install" && i + 1 < args.size()) {
            opts.portable_install = true;
            opts.portable_root = args[++i];
            continue;
        }
        if (al == "--dry-run") {
            opts.dry_run = true;
            continue;
        }
        if (al == "--receipt-dir" && i + 1 < args.size()) {
            opts.receipt_dir_override = args[++i];
            continue;
        }
        if (al == "--continue-on-error" || al == "-c") {
            opts.continue_on_error = true;
            continue;
        }
        if (al == "--ignore-missing-cabs") {
            opts.ignore_missing_cabs = true;
            continue;
        }
        if (al == "--via-service") {
            via_service = true;
            continue;
        }

        // Standard MSI PROPERTY=VALUE pair
        auto eq = a.find('=');
        if (eq != std::string::npos && eq > 0) {
            std::string k = a.substr(0, eq);
            std::string v = a.substr(eq + 1);
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            opts.properties[k] = v;
            continue;
        }

        // Bare .msi/.msm file passed directly (e.g. double-click association)
        if (target.empty()) {
            target = a;
            if (action == Action::None) action = Action::Install;
        }
    }

    if (action == Action::ListInstalled) {
        auto list = lessmsi::MsiDirectInstaller::list_installed(opts.receipt_dir_override);
        if (list.empty()) {
            std::cout << "No packages currently registered in LessMSI Direct Installer.\n";
            return 0;
        }
        for (const auto& r : list) {
            std::cout << r.product_code << "\t" << r.product_name << "\t" << r.product_version
                      << "\t" << r.install_dir << (r.per_user ? "\t[per-user]" : "\t[machine]") << "\n";
        }
        return 0;
    }

    if (action == Action::None || target.empty()) {
        show_usage();
        return 1639; // ERROR_INVALID_COMMAND_LINE
    }

#ifdef _WIN32
    if (via_service) {
        std::string verb = (action == Action::Uninstall) ? "UNINSTALL" :
                           (action == Action::Admin) ? "ADMIN" : "INSTALL";
        std::string payload = verb + "\t" + target;
        if (opts.per_user) payload += "\t--per-user";
        if (!opts.run_custom_actions) payload += "\t--no-custom-actions";
        if (opts.dry_run) payload += "\t--dry-run";
        for (const auto& kv : opts.properties) {
            payload += "\t" + kv.first + "=" + kv.second;
        }
        return dispatch_via_service(payload);
    }
#else
    (void)via_service;
#endif

    if (!opts.quiet) {
        opts.log_cb = [](const std::string& line) { std::cout << line << "\n"; };
    }

    if (action == Action::Admin) {
        std::string tdir;
        if (opts.properties.count("TARGETDIR")) tdir = opts.properties["TARGETDIR"];
        else if (!opts.portable_root.empty()) tdir = opts.portable_root;
        else tdir = lessmsi::utf8_from_fs_path(lessmsi::fs_path_from_utf8(target).stem());
        auto res = lessmsi::MsiDirectInstaller::admin_extract(target, tdir, opts);
        if (!res.success) {
            std::cerr << "Error (" << res.msi_exit_code << "): " << res.fatal_error << "\n";
            return res.msi_exit_code;
        }
        if (!opts.quiet) {
            std::cout << "Admin extract complete: " << res.files_installed << " file(s) -> '" << res.install_dir << "'.\n";
        }
        return 0;
    }

    if (action == Action::Uninstall) {
        auto res = lessmsi::MsiDirectInstaller::uninstall(target, opts);
        if (!res.success) {
            std::cerr << "Uninstall error (" << res.msi_exit_code << "): " << res.fatal_error << "\n";
            return res.msi_exit_code;
        }
        if (!opts.quiet) {
            std::cout << "Uninstalled " << res.product_name << " (" << res.product_code << "): "
                      << res.files_removed << " file(s), " << res.shortcuts_removed << " shortcut(s), "
                      << res.registry_removed << " registry value(s), " << res.dirs_removed << " empty dir(s) removed.\n";
        }
        return 0;
    }

    // Install or Repair
    auto res = lessmsi::MsiDirectInstaller::install(target, opts);
    if (!res.success) {
        std::cerr << "Install error (" << res.msi_exit_code << "): " << res.fatal_error << "\n";
        return res.msi_exit_code;
    }
    if (!opts.quiet) {
        std::cout << "Installed " << res.product_name << " " << res.product_version
                  << " (" << res.product_code << ") -> '" << res.install_dir << "'\n"
                  << "  Files: " << res.files_installed
                  << "  Registry: " << res.registry_written
                  << "  Shortcuts: " << res.shortcuts_created
                  << "  Env: " << res.env_written
                  << "  INI: " << res.ini_written
                  << "  CustomActions: " << res.custom_actions_run << " run / " << res.custom_actions_skipped << " skipped\n";
    }
    return 0;
}
