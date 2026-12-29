#ifdef _WIN32

#include <lessmsi/msi_installer.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <windows.h>

#include <atomic>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr const wchar_t* kServiceName    = L"LessMSIService";
constexpr const wchar_t* kServiceDisplay = L"LessMSI Direct Installer Service";
constexpr const wchar_t* kServiceDesc    = L"Drop-in native Windows Installer replacement service (serialized MSI direct install/uninstall queue).";
constexpr const wchar_t* kPipeName       = L"\\\\.\\pipe\\LessMSIService";

SERVICE_STATUS_HANDLE g_svc_status_handle = nullptr;
SERVICE_STATUS        g_svc_status{};
std::atomic<bool>     g_stop_requested{false};
std::mutex            g_install_mutex; // Serializes concurrent installs like msiserver

void report_svc_state(DWORD state, DWORD exit_code = NO_ERROR, DWORD wait_hint = 0) {
    if (!g_svc_status_handle) return;
    g_svc_status.dwCurrentState = state;
    g_svc_status.dwWin32ExitCode = exit_code;
    g_svc_status.dwWaitHint = wait_hint;
    g_svc_status.dwControlsAccepted = (state == SERVICE_RUNNING)
                                          ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN)
                                          : 0;
    SetServiceStatus(g_svc_status_handle, &g_svc_status);
}

std::string handle_pipe_request(const std::string& req_line) {
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= req_line.size()) {
        size_t tab = req_line.find('\t', pos);
        std::string seg = (tab == std::string::npos) ? req_line.substr(pos) : req_line.substr(pos, tab - pos);
        while (!seg.empty() && (seg.back() == '\r' || seg.back() == '\n')) seg.pop_back();
        if (!seg.empty()) parts.push_back(std::move(seg));
        if (tab == std::string::npos) break;
        pos = tab + 1;
    }
    if (parts.empty()) return "ERROR: Empty request\nEXIT:1639\n";

    std::string cmd = lessmsi::to_lower_ascii(parts[0]);
    if (cmd == "ping") {
        return std::string("PONG LessMSIService ") + LESSMSI_VERSION_STRING + "\nEXIT:0\n";
    }
    if (cmd == "list") {
        std::ostringstream o;
        for (const auto& r : lessmsi::MsiDirectInstaller::list_installed()) {
            o << r.product_code << "\t" << r.product_name << "\t" << r.product_version << "\t" << r.install_dir << "\n";
        }
        o << "EXIT:0\n";
        return o.str();
    }
    if (parts.size() < 2) return "ERROR: Missing package or ProductCode\nEXIT:1639\n";

    lessmsi::InstallOptions opts;
    for (size_t i = 2; i < parts.size(); ++i) {
        const auto& tok = parts[i];
        if (tok == "--per-user") opts.per_user = true;
        else if (tok == "--no-custom-actions") opts.run_custom_actions = false;
        else if (tok == "--dry-run") opts.dry_run = true;
        else {
            auto eq = tok.find('=');
            if (eq != std::string::npos && eq > 0) {
                opts.properties[tok.substr(0, eq)] = tok.substr(eq + 1);
            }
        }
    }

    std::ostringstream log_out;
    opts.log_cb = [&](const std::string& line) { log_out << line << "\n"; };

    std::lock_guard<std::mutex> lk(g_install_mutex);
    if (cmd == "install") {
        auto res = lessmsi::MsiDirectInstaller::install(parts[1], opts);
        if (!res.success) log_out << "ERROR: " << res.fatal_error << "\n";
        else log_out << "OK: Installed " << res.product_name << " (" << res.files_installed << " files)\n";
        log_out << "EXIT:" << res.msi_exit_code << "\n";
        return log_out.str();
    }
    if (cmd == "uninstall") {
        auto res = lessmsi::MsiDirectInstaller::uninstall(parts[1], opts);
        if (!res.success) log_out << "ERROR: " << res.fatal_error << "\n";
        else log_out << "OK: Uninstalled " << res.product_name << " (" << res.files_removed << " files removed)\n";
        log_out << "EXIT:" << res.msi_exit_code << "\n";
        return log_out.str();
    }
    if (cmd == "admin") {
        std::string tdir = opts.properties.count("TARGETDIR") ? opts.properties["TARGETDIR"] : "extracted";
        auto res = lessmsi::MsiDirectInstaller::admin_extract(parts[1], tdir, opts);
        if (!res.success) log_out << "ERROR: " << res.fatal_error << "\n";
        else log_out << "OK: Extracted " << res.files_installed << " files -> " << res.install_dir << "\n";
        log_out << "EXIT:" << res.msi_exit_code << "\n";
        return log_out.str();
    }
    return "ERROR: Unknown command '" + parts[0] + "'\nEXIT:1639\n";
}

void run_pipe_server_loop() {
    while (!g_stop_requested.load()) {
        HANDLE hpipe = CreateNamedPipeW(
            kPipeName,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            65536, 65536, 0, nullptr);
        if (hpipe == INVALID_HANDLE_VALUE) {
            Sleep(250);
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        BOOL connected = ConnectNamedPipe(hpipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                while (!g_stop_requested.load()) {
                    DWORD w = WaitForSingleObject(ov.hEvent, 250);
                    if (w == WAIT_OBJECT_0) { connected = TRUE; break; }
                }
            } else if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }
        if (ov.hEvent) CloseHandle(ov.hEvent);

        if (!connected || g_stop_requested.load()) {
            CancelIo(hpipe);
            CloseHandle(hpipe);
            continue;
        }

        std::string req;
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(hpipe, buf, sizeof(buf) - 1, &got, nullptr) && got > 0) {
            buf[got] = '\0';
            req += buf;
            if (req.find('\n') != std::string::npos) break;
        }

        std::string resp = handle_pipe_request(req);
        DWORD written = 0;
        WriteFile(hpipe, resp.data(), static_cast<DWORD>(resp.size()), &written, nullptr);
        FlushFileBuffers(hpipe);
        DisconnectNamedPipe(hpipe);
        CloseHandle(hpipe);
    }
}

DWORD WINAPI service_ctrl_handler(DWORD ctrl, DWORD, LPVOID, LPVOID) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        report_svc_state(SERVICE_STOP_PENDING, NO_ERROR, 3000);
        g_stop_requested.store(true);
        return NO_ERROR;
    }
    return NO_ERROR;
}

void WINAPI service_main(DWORD, LPWSTR*) {
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status_handle = RegisterServiceCtrlHandlerExW(kServiceName, service_ctrl_handler, nullptr);
    if (!g_svc_status_handle) return;
    report_svc_state(SERVICE_START_PENDING, NO_ERROR, 3000);
    report_svc_state(SERVICE_RUNNING);
    run_pipe_server_loop();
    report_svc_state(SERVICE_STOPPED);
}

int install_service() {
    wchar_t exe_path[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH * 4);
    std::wstring cmd = std::wstring(L"\"") + exe_path + L"\" --run-service";

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        std::cerr << "Error: OpenSCManagerW failed (run as Administrator). Win32 error: " << GetLastError() << "\n";
        return 1;
    }
    SC_HANDLE svc = CreateServiceW(
        scm, kServiceName, kServiceDisplay, SERVICE_ALL_ACCESS,
        SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
        cmd.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!svc) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_EXISTS) {
            std::cout << "LessMSIService is already installed.\n";
            CloseServiceHandle(scm);
            return 0;
        }
        std::cerr << "Error: CreateServiceW failed. Win32 error: " << err << "\n";
        CloseServiceHandle(scm);
        return 1;
    }
    SERVICE_DESCRIPTIONW desc{};
    desc.lpDescription = const_cast<LPWSTR>(kServiceDesc);
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    std::cout << "Installed Windows Service 'LessMSIService' successfully.\n";
    return 0;
}

int uninstall_service() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) { std::cerr << "Error: OpenSCManagerW failed (run as Administrator).\n"; return 1; }
    SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        std::cout << "LessMSIService is not installed.\n";
        return 0;
    }
    SERVICE_STATUS ss{};
    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    BOOL ok = DeleteService(svc);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok) { std::cerr << "Error: DeleteService failed.\n"; return 1; }
    std::cout << "Removed Windows Service 'LessMSIService'.\n";
    return 0;
}

int start_or_stop_service(bool start) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) { std::cerr << "Error: OpenSCManagerW failed (run as Administrator).\n"; return 1; }
    SC_HANDLE svc = OpenServiceW(scm, kServiceName, start ? SERVICE_START : SERVICE_STOP);
    if (!svc) { CloseServiceHandle(scm); std::cerr << "Error: LessMSIService not found.\n"; return 1; }
    BOOL ok = FALSE;
    if (start) {
        ok = StartServiceW(svc, 0, nullptr);
    } else {
        SERVICE_STATUS ss{};
        ok = ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    }
    DWORD err = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && !(start && err == ERROR_SERVICE_ALREADY_RUNNING)) {
        std::cerr << "Error: Service control failed (Win32 error " << err << ").\n";
        return 1;
    }
    std::cout << (start ? "LessMSIService started.\n" : "LessMSIService stopped.\n");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    bool do_install = false, do_uninstall = false, do_start = false, do_stop = false;
    bool do_console = false, do_service = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--install-service") do_install = true;
        else if (a == L"--uninstall-service") do_uninstall = true;
        else if (a == L"--start-service") do_start = true;
        else if (a == L"--stop-service") do_stop = true;
        else if (a == L"--console") do_console = true;
        else if (a == L"--run-service") do_service = true;
        else if (a == L"--help" || a == L"-h" || a == L"/?") {
            std::cout << "LessMSIService " LESSMSI_VERSION_STRING " — Native MSI Replacement Service\n"
                      << "Usage:\n"
                      << "  lessmsi-service.exe --install-service [--start-service]\n"
                      << "  lessmsi-service.exe --start-service | --stop-service | --uninstall-service\n"
                      << "  lessmsi-service.exe --console       (run named-pipe server in foreground)\n";
            return 0;
        }
    }

    if (do_install) {
        int rc = install_service();
        if (rc != 0) return rc;
        if (do_start) return start_or_stop_service(true);
        return 0;
    }
    if (do_uninstall) return uninstall_service();
    if (do_start) return start_or_stop_service(true);
    if (do_stop) return start_or_stop_service(false);

    if (do_console) {
        std::cout << "LessMSIService " LESSMSI_VERSION_STRING " listening on \\\\.\\pipe\\LessMSIService (Ctrl+C to stop)...\n";
        run_pipe_server_loop();
        return 0;
    }

    if (do_service || argc == 1) {
        SERVICE_TABLE_ENTRYW table[] = {
            {const_cast<LPWSTR>(kServiceName), service_main},
            {nullptr, nullptr}
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            std::cout << "LessMSIService " LESSMSI_VERSION_STRING " — run with --install-service, --console, or --help.\n";
        }
        return 0;
    }
    return 0;
}

#else
int main() { return 0; }
#endif
