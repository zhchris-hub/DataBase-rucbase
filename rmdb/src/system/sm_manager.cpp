/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "sm_manager.h"

#include <fcntl.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <set>

#include "record/rm.h"
#include "record_printer.h"

namespace {
void sync_path(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) throw UnixError();
    int result = ::fsync(fd);
    ::close(fd);
    if (result < 0) throw UnixError();
}
}

bool SmManager::is_dir(const std::string& db_name) {
    return std::filesystem::is_directory(db_name);
}

void SmManager::create_db(const std::string& db_name) {
    if (std::filesystem::exists(db_name)) throw DatabaseExistsError(db_name);
    std::filesystem::create_directory(db_name);
    DbMeta meta;
    meta.name_ = std::filesystem::path(db_name).filename().string();
    const auto meta_path = (std::filesystem::path(db_name) / DB_META_NAME).string();
    std::ofstream out(meta_path);
    if (!(out << meta)) throw InternalError("Cannot write database metadata");
    out.close();
    if (!out) throw InternalError("Cannot close database metadata");
    disk_manager_->create_file((std::filesystem::path(db_name) / LOG_FILE_NAME).string());
    sync_path(meta_path);
    sync_path(db_name);
}

void SmManager::drop_db(const std::string& db_name) {
    if (!is_dir(db_name)) throw DatabaseNotFoundError(db_name);
    std::filesystem::remove_all(db_name);
}

void SmManager::open_db(const std::string& db_name, bool defer_indexes) {
    if (!is_dir(db_name)) throw DatabaseNotFoundError(db_name);
    if (!db_parent_.empty()) throw InternalError("A database is already open");
    const auto parent = std::filesystem::current_path();
    std::filesystem::current_path(db_name);
    try {
        DbMeta loaded;
        std::ifstream in(DB_META_NAME);
        if (!(in >> loaded)) throw InternalError("Invalid database metadata");
        db_ = std::move(loaded);
        for (auto& [name, tab] : db_.tabs_) {
            fhs_.emplace(name, rm_manager_->open_file(name));
            refresh_index_flags(tab);
            if (defer_indexes) continue;
            for (const auto& index : tab.indexes) {
                auto ix_name = ix_manager_->get_index_name(name, index.cols);
                std::string legacy_name = name;
                for (const auto& column : index.cols) legacy_name += "_" + column.name;
                legacy_name += ".idx";
                if (ix_name != legacy_name && !disk_manager_->is_file(ix_name) && disk_manager_->is_file(legacy_name)) {
                    std::filesystem::rename(legacy_name, ix_name);
                }
                ihs_.emplace(ix_name, ix_manager_->open_index(name, index.cols));
            }
        }
        db_parent_ = parent.string();
    } catch (...) {
        for (auto& [name, index] : ihs_) {
            try { ix_manager_->close_index(index.get()); } catch (...) {}
        }
        ihs_.clear();
        for (auto& [name, file] : fhs_) {
            try { rm_manager_->close_file(file.get()); } catch (...) {}
        }
        fhs_.clear();
        db_ = DbMeta{};
        disk_manager_->close_log();
        std::filesystem::current_path(parent);
        throw;
    }
}

void SmManager::flush_meta() {
    const std::string temporary = std::string(DB_META_NAME) + ".tmp";
    std::ofstream out(temporary, std::ios::trunc);
    if (!(out << db_)) throw InternalError("Cannot write database metadata");
    out.close();
    if (!out) throw InternalError("Cannot close database metadata");
    sync_path(temporary);
    std::filesystem::rename(temporary, DB_META_NAME);
    sync_path(".");
}

void SmManager::flush_tables() {
    for (auto& [name, file] : fhs_) {
        file->flush_file_header();
        buffer_pool_manager_->flush_all_pages(file->GetFd());
        disk_manager_->sync_file(file->GetFd());
    }
    for (auto& [name, index] : ihs_) ix_manager_->flush_index(index.get());
    flush_meta();
}

void SmManager::close_db() {
    if (db_parent_.empty()) return;
    flush_tables();
    for (auto& [name, file] : fhs_) rm_manager_->close_file(file.get());
    fhs_.clear();
    for (auto& [name, index] : ihs_) ix_manager_->close_index(index.get());
    ihs_.clear();
    disk_manager_->close_log();
    std::filesystem::current_path(db_parent_);
    db_parent_.clear();
    db_ = DbMeta{};
}

void SmManager::show_tables(Context* context) {
    std::fstream outfile;
    outfile.open("output.txt", std::ios::out | std::ios::app);
    outfile << "| Tables |\n";
    RecordPrinter printer(1);
    printer.print_separator(context);
    printer.print_record({"Tables"}, context);
    printer.print_separator(context);
    for (auto &entry : db_.tabs_) {
        auto &tab = entry.second;
        printer.print_record({tab.name}, context);
        outfile << "| " << tab.name << " |\n";
    }
    printer.print_separator(context);
    outfile.close();
}

/**
 * @description: 显示表的元数据
 * @param {string&} tab_name 表名称
 * @param {Context*} context 
 */
void SmManager::desc_table(const std::string& tab_name, Context* context) {
    TabMeta &tab = db_.get_table(tab_name);

    std::vector<std::string> captions = {"Field", "Type", "Index"};
    RecordPrinter printer(captions.size());
    // Print header
    printer.print_separator(context);
    printer.print_record(captions, context);
    printer.print_separator(context);
    // Print fields
    for (auto &col : tab.cols) {
        std::vector<std::string> field_info = {col.name, coltype2str(col.type), col.index ? "YES" : "NO"};
        printer.print_record(field_info, context);
    }
    // Print footer
    printer.print_separator(context);
}

void SmManager::create_table(const std::string& tab_name, const std::vector<ColDef>& col_defs, Context* context) {
    if (db_.is_table(tab_name)) throw TableExistsError(tab_name);
    if (col_defs.empty()) throw InternalError("A table needs at least one column");
    TabMeta tab;
    tab.name = tab_name;
    int offset = 0;
    std::set<std::string> names;
    for (const auto& def : col_defs) {
        if (!names.insert(def.name).second) throw InternalError("Duplicate column: " + def.name);
        if (def.len <= 0 || (def.type != TYPE_STRING && def.len != sizeof(int))) {
            throw InvalidColLengthError(def.len);
        }
        if (def.len > RM_MAX_RECORD_SIZE - offset) throw InvalidRecordSizeError(def.len);
        tab.cols.push_back({tab_name, def.name, def.type, def.len, offset, false});
        offset += def.len;
    }
    if (disk_manager_->is_file(tab_name)) rm_manager_->destroy_file(tab_name);
    rm_manager_->create_file(tab_name, offset);
    fhs_.emplace(tab_name, rm_manager_->open_file(tab_name));
    fhs_.at(tab_name)->flush_file_header();
    disk_manager_->sync_file(fhs_.at(tab_name)->GetFd());
    db_.tabs_.emplace(tab_name, std::move(tab));
    flush_meta();
}

void SmManager::drop_table(const std::string& tab_name, Context* context) {
    const TabMeta tab = db_.get_table(tab_name);
    for (const auto& index : tab.indexes) {
        auto name = ix_manager_->get_index_name(tab_name, index.cols);
        ix_manager_->close_index(ihs_.at(name).get());
        ihs_.erase(name);
    }
    rm_manager_->close_file(fhs_.at(tab_name).get());
    fhs_.erase(tab_name);
    db_.tabs_.erase(tab_name);
    flush_meta();
    for (const auto& index : tab.indexes) ix_manager_->destroy_index(tab_name, index.cols);
    rm_manager_->destroy_file(tab_name);
    sync_path(".");
}

void SmManager::refresh_index_flags(TabMeta& tab) {
    for (auto& col : tab.cols) {
        col.index = false;
        for (const auto& index : tab.indexes) {
            for (const auto& indexed : index.cols) {
                if (indexed.name == col.name) col.index = true;
            }
        }
    }
}

std::unique_ptr<IxIndexHandle> SmManager::build_index(const std::string& tab_name, const IndexMeta& index) {
    ix_manager_->create_index(tab_name, index.cols);
    auto handle = ix_manager_->open_index(tab_name, index.cols);
    try {
        auto* file = fhs_.at(tab_name).get();
        std::vector<char> key(index.col_tot_len);
        for (RmScan scan(file); !scan.is_end(); scan.next()) {
            auto row = file->get_record(scan.rid(), nullptr);
            int offset = 0;
            for (const auto& col : index.cols) {
                memcpy(key.data() + offset, row->data + col.offset, col.len);
                offset += col.len;
            }
            if (handle->insert_entry(key.data(), scan.rid(), nullptr) == IX_NO_PAGE) {
                throw InternalError("Duplicate key while building index");
            }
        }
        ix_manager_->flush_index(handle.get());
    } catch (...) {
        ix_manager_->close_index(handle.get());
        ix_manager_->destroy_index(tab_name, index.cols);
        throw;
    }
    return handle;
}

void SmManager::create_index(const std::string& tab_name, const std::vector<std::string>& col_names, Context* context) {
    auto& tab = db_.get_table(tab_name);
    if (tab.is_index(col_names)) throw IndexExistsError(tab_name, col_names);
    if (col_names.empty()) throw InternalError("An index needs at least one column");
    IndexMeta index{tab_name, 0, static_cast<int>(col_names.size()), {}};
    std::set<std::string> names;
    for (const auto& name : col_names) {
        if (!names.insert(name).second) throw InternalError("Duplicate index column: " + name);
        auto col = *tab.get_col(name);
        index.col_tot_len += col.len;
        index.cols.push_back(col);
    }
    const auto ix_name = ix_manager_->get_index_name(tab_name, index.cols);
    // 上次建索引若在元数据落盘前退出，留下的文件可以重新生成。
    if (ix_manager_->exists(tab_name, index.cols)) ix_manager_->destroy_index(tab_name, index.cols);
    auto handle = build_index(tab_name, index);
    ihs_.emplace(ix_name, std::move(handle));
    tab.indexes.push_back(std::move(index));
    refresh_index_flags(tab);
    flush_meta();
}

void SmManager::rebuild_indexes(const std::string& tab_name) {
    const auto& tab = db_.get_table(tab_name);
    for (const auto& index : tab.indexes) {
        const auto name = ix_manager_->get_index_name(tab_name, index.cols);
        auto old = ihs_.find(name);
        if (old != ihs_.end()) {
            ix_manager_->close_index(old->second.get());
            ihs_.erase(old);
        }
        if (ix_manager_->exists(tab_name, index.cols)) ix_manager_->destroy_index(tab_name, index.cols);
        ihs_.emplace(name, build_index(tab_name, index));
    }
}

void SmManager::rebuild_indexes() {
    for (const auto& [name, tab] : db_.tabs_) rebuild_indexes(name);
}

void SmManager::drop_index(const std::string& tab_name, const std::vector<std::string>& col_names, Context* context) {
    auto& tab = db_.get_table(tab_name);
    const auto cols = tab.get_index_meta(col_names)->cols;
    drop_index(tab_name, cols, context);
}

void SmManager::drop_index(const std::string& tab_name, const std::vector<ColMeta>& cols, Context* context) {
    auto& tab = db_.get_table(tab_name);
    std::vector<std::string> names;
    for (const auto& col : cols) names.push_back(col.name);
    auto meta = tab.get_index_meta(names);
    auto ix_name = ix_manager_->get_index_name(tab_name, cols);
    ix_manager_->close_index(ihs_.at(ix_name).get());
    ihs_.erase(ix_name);
    const auto removed_columns = cols;
    tab.indexes.erase(meta);
    refresh_index_flags(tab);
    flush_meta();
    ix_manager_->destroy_index(tab_name, removed_columns);
    sync_path(".");
}
