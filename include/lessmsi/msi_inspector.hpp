#pragma once

#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_extractor.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace lessmsi {

struct CustomActionFinding {
    std::string action;
    int32_t type = 0;
    std::string source;
    std::string target;
    std::string kind_desc;
    std::vector<std::string> flags;
    bool no_impersonate = false; // #2: elevated SYSTEM execution bit (0x0800)
    bool is_script = false;
    bool is_executable = false;
    std::string severity; // "HIGH", "MEDIUM", "INFO"
};

struct AuditReport {
    std::string package_path;
    std::string package_version;
    bool has_digital_signature = false;
    int digital_cert_count = 0;
    int file_hash_count = 0;
    int custom_action_count = 0;
    int elevated_action_count = 0;
    int script_action_count = 0;
    bool directory_graph_valid = true;
    std::string directory_graph_error;
    std::vector<CustomActionFinding> custom_actions;
    std::vector<std::string> extracted_scripts;

    std::string to_text() const;
    std::string to_json() const;
};

struct DiffEntry {
    std::string kind; // "added", "removed", "changed"
    std::string key;
    std::string old_val;
    std::string new_val;
};

struct DiffReport {
    std::string path_a;
    std::string path_b;
    std::vector<DiffEntry> files;
    std::vector<DiffEntry> properties;
    std::vector<DiffEntry> registry;
    std::vector<DiffEntry> custom_actions;

    std::string to_text() const;
    std::string to_json() const;
};

struct TransformInfo {
    std::string name; // Storage name (or "(root)" for standalone .mst)
    SummaryInfo summary;
    std::vector<std::string> modified_tables;
    std::vector<std::string> added_strings;
    std::vector<std::string> cab_streams;
};

struct TransformReport {
    std::string package_path;
    std::vector<TransformInfo> transforms;

    std::string to_text() const;
    std::string to_json() const;
};

class MsiInspector {
public:
    // Export MSI Registry table to a Windows Registry Editor Version 5.00 (.reg) string (#54)
    static std::string export_registry_reg(const MsiDatabase& db, bool expand_properties = true);

    // Dump all MSI tables to out_dir as .csv or .json (#45)
    static bool dump_all_tables(const MsiDatabase& db, const std::string& out_dir,
                                bool as_json, int& tables_written, std::string& error);

    // Security & CustomAction audit (also detects NoImpersonate #2 & extracts inline scripts)
    static AuditReport audit(const MsiDatabase& db, const std::string& extract_scripts_dir = "");

    // Side-by-side comparison of two MSI/MSM packages
    static DiffReport diff(const MsiDatabase& db_a, const MsiDatabase& db_b, bool hash_files = false);

    // Parse standalone .mst transform OR embedded transform substorages inside an .msp patch
    static TransformReport inspect_transforms(const MsiDatabase& db);

    // Format file listing (lessmsi ls) as text or JSON
    static std::string format_file_list(const std::vector<MsiFileEntry>& files, bool as_json);
    // Format summary info as JSON
    static std::string format_summary_json(const SummaryInfo& info, const std::string& version);
    // Format VerifyResult as text or JSON
    static std::string format_verify_result(const VerifyResult& vr, bool as_json);
};

} // namespace lessmsi
