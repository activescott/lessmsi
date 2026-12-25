#include <lessmsi/lessmsi_c.h>
#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/version.hpp>

#include <cstdlib>
#include <cstring>
#include <string>

struct lessmsi_db_handle {
    lessmsi::MsiDatabase db;
};

namespace {

char* dup_cstr(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

void write_err(char* buf, size_t len, const std::string& msg) {
    if (!buf || len == 0) return;
    size_t n = msg.size() < (len - 1) ? msg.size() : (len - 1);
    std::memcpy(buf, msg.data(), n);
    buf[n] = '\0';
}

} // namespace

extern "C" {

const char* lessmsi_version(void) {
    return LESSMSI_VERSION_STRING;
}

void lessmsi_free_string(char* str) {
    std::free(str);
}

lessmsi_db_t* lessmsi_open(const char* path, char* err_buf, size_t err_buf_len) {
    if (!path) {
        write_err(err_buf, err_buf_len, "Null path");
        return nullptr;
    }
    auto* h = new lessmsi_db_handle();
    std::string err;
    if (!h->db.open(path, err)) {
        write_err(err_buf, err_buf_len, err);
        delete h;
        return nullptr;
    }
    return h;
}

void lessmsi_close(lessmsi_db_t* db) {
    delete db;
}

char* lessmsi_get_package_version_alloc(lessmsi_db_t* db) {
    if (!db) return nullptr;
    std::string ver;
    if (!db->db.get_version(ver)) return nullptr;
    return dup_cstr(ver);
}

char* lessmsi_list_files_json_alloc(lessmsi_db_t* db, int msiexec_layout) {
    if (!db) return nullptr;
    std::vector<lessmsi::MsiFileEntry> files;
    std::string err;
    if (!lessmsi::MsiExtractor::load_files(db->db, files, err, msiexec_layout != 0)) return nullptr;
    return dup_cstr(lessmsi::MsiInspector::format_file_list(files, true));
}

char* lessmsi_list_table_csv_alloc(lessmsi_db_t* db, const char* table_name) {
    if (!db || !table_name) return nullptr;
    lessmsi::MsiTable tbl;
    std::string err;
    if (!db->db.read_table(table_name, tbl, err)) return nullptr;
    return dup_cstr(tbl.to_csv());
}

char* lessmsi_list_table_json_alloc(lessmsi_db_t* db, const char* table_name) {
    if (!db || !table_name) return nullptr;
    lessmsi::MsiTable tbl;
    std::string err;
    if (!db->db.read_table(table_name, tbl, err)) return nullptr;
    return dup_cstr(tbl.to_json());
}

char* lessmsi_export_registry_alloc(lessmsi_db_t* db, int expand_properties) {
    if (!db) return nullptr;
    return dup_cstr(lessmsi::MsiInspector::export_registry_reg(db->db, expand_properties != 0));
}

char* lessmsi_audit_json_alloc(lessmsi_db_t* db) {
    if (!db) return nullptr;
    auto rep = lessmsi::MsiInspector::audit(db->db);
    return dup_cstr(rep.to_json());
}

int lessmsi_extract(lessmsi_db_t* db, const char* out_dir, int mode,
                    int msiexec_layout, int continue_on_error,
                    char* err_buf, size_t err_buf_len) {
    if (!db || !out_dir) {
        write_err(err_buf, err_buf_len, "Invalid argument");
        return -1;
    }
    lessmsi::ExtractionOptions opts;
    switch (mode) {
        case 1: opts.mode = lessmsi::ExtractionMode::Overwrite; break;
        case 2: opts.mode = lessmsi::ExtractionMode::OverwriteFlat; break;
        case 3: opts.mode = lessmsi::ExtractionMode::RenameFlat; break;
        default: opts.mode = lessmsi::ExtractionMode::PreserveDirectories; break;
    }
    opts.msiexec_layout = (msiexec_layout != 0);
    opts.continue_on_error = (continue_on_error != 0);
    auto res = lessmsi::MsiExtractor::extract(db->db, out_dir, opts);
    if (!res.success) {
        write_err(err_buf, err_buf_len, res.fatal_error);
        return -1;
    }
    return res.files_extracted;
}

} // extern "C"
