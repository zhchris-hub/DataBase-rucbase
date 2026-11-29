#pragma once

#include "transaction_manager.h"
#include "record/rm_scan.h"

namespace txn_access {
inline void lock_read(SmManager *sm, const std::string &table, Context *ctx) {
    if (!ctx || !ctx->txn_) return;
    auto fd = sm->fhs_.at(table)->GetFd();
    if (ctx->txn_mgr_) ctx->txn_mgr_->acquire_read(ctx->txn_, fd);
    else if (ctx->lock_mgr_) ctx->lock_mgr_->lock_shared_on_table(ctx->txn_, fd);
}
inline void lock_write(SmManager *sm, const std::string &table, Context *ctx) {
    if (!ctx || !ctx->txn_) return;
    auto fd = sm->fhs_.at(table)->GetFd();
    if (ctx->txn_mgr_) ctx->txn_mgr_->acquire_write(ctx->txn_, table, fd);
    else if (ctx->lock_mgr_) ctx->lock_mgr_->lock_exclusive_on_table(ctx->txn_, fd);
    ctx->txn_->touched_tables_.insert(table);
}
inline std::unique_lock<std::recursive_mutex> guard(Context *ctx) {
    return ctx && ctx->txn_mgr_ ? ctx->txn_mgr_->mutation_guard()
                               : std::unique_lock<std::recursive_mutex>();
}
inline std::vector<char> index_key(const IndexMeta &index, const RmRecord &record) {
    std::vector<char> key(index.col_tot_len);
    size_t offset = 0;
    for (auto &col : index.cols) {
        memcpy(key.data() + offset, record.data + col.offset, col.len);
        offset += col.len;
    }
    return key;
}
inline void check_unique(SmManager *sm, const std::string &table, const RmRecord &record,
                         const Rid *excluded = nullptr) {
    auto &tab = sm->db_.get_table(table);
    for (auto &index : tab.indexes) {
        auto name = sm->get_ix_manager()->get_index_name(table, index.cols);
        auto key = index_key(index, record);
        std::vector<Rid> found;
        sm->ihs_.at(name)->get_value(key.data(), &found, nullptr);
        for (auto rid : found)
            if (!excluded || rid != *excluded) throw RMDBError("Duplicate index key");
    }
}
inline void delete_indexes(SmManager *sm, const std::string &table, const RmRecord &record,
                           Transaction *txn) {
    for (auto &index : sm->db_.get_table(table).indexes) {
        auto name = sm->get_ix_manager()->get_index_name(table, index.cols);
        auto key = index_key(index, record);
        sm->ihs_.at(name)->delete_entry(key.data(), txn);
    }
}
inline void insert_indexes(SmManager *sm, const std::string &table, Rid rid,
                           const RmRecord &record, Transaction *txn) {
    for (auto &index : sm->db_.get_table(table).indexes) {
        auto name = sm->get_ix_manager()->get_index_name(table, index.cols);
        auto key = index_key(index, record);
        if (sm->ihs_.at(name)->insert_entry(key.data(), rid, txn) == IX_NO_PAGE)
            throw RMDBError("Duplicate index key");
    }
}
inline std::unique_ptr<RmRecord> read(SmManager *sm, const std::string &table, Rid rid, Context *ctx) {
    if (ctx && ctx->txn_mgr_) return ctx->txn_mgr_->read_visible(ctx->txn_, table, rid);
    lock_read(sm, table, ctx);
    return sm->fhs_.at(table)->get_record(rid, ctx);
}
inline Rid insert(SmManager *sm, const std::string &table, RmRecord &record, Context *ctx) {
    lock_write(sm, table, ctx);
    auto locked = guard(ctx);
    check_unique(sm, table, record);
    auto *txn = ctx ? ctx->txn_ : nullptr;
    auto rid = sm->fhs_.at(table)->insert_record(record.data, ctx);
    if (txn) txn->append_write_record(new WriteRecord(WType::INSERT_TUPLE, table, rid));
    if (ctx && ctx->txn_mgr_) {
        ctx->txn_mgr_->prepare_write(txn, table, rid, nullptr, true);
        ctx->txn_mgr_->publish_write(txn, table, rid, &record);
    }
    insert_indexes(sm, table, rid, record, txn);
    return rid;
}
inline void update(SmManager *sm, const std::string &table, Rid rid, RmRecord &record, Context *ctx) {
    lock_write(sm, table, ctx);
    auto locked = guard(ctx);
    auto *fh = sm->fhs_.at(table).get();
    auto *txn = ctx ? ctx->txn_ : nullptr;
    if (!fh->is_record(rid)) {
        if (txn) throw TransactionAbortException(txn->get_transaction_id(), AbortReason::WRITE_CONFLICT);
        throw RMDBError("Record no longer exists");
    }
    auto before = fh->get_record(rid, ctx);
    if (ctx && ctx->txn_mgr_) ctx->txn_mgr_->prepare_write(txn, table, rid, before.get());
    check_unique(sm, table, record, &rid);
    if (txn) txn->append_write_record(new WriteRecord(WType::UPDATE_TUPLE, table, rid, *before));
    fh->update_record(rid, record.data, ctx);
    delete_indexes(sm, table, *before, txn);
    insert_indexes(sm, table, rid, record, txn);
    if (ctx && ctx->txn_mgr_) ctx->txn_mgr_->publish_write(txn, table, rid, &record);
}
inline void erase(SmManager *sm, const std::string &table, Rid rid, Context *ctx) {
    lock_write(sm, table, ctx);
    auto locked = guard(ctx);
    auto *fh = sm->fhs_.at(table).get();
    auto *txn = ctx ? ctx->txn_ : nullptr;
    if (!fh->is_record(rid)) {
        if (txn) throw TransactionAbortException(txn->get_transaction_id(), AbortReason::WRITE_CONFLICT);
        throw RMDBError("Record no longer exists");
    }
    auto before = fh->get_record(rid, ctx);
    if (ctx && ctx->txn_mgr_) ctx->txn_mgr_->prepare_write(txn, table, rid, before.get());
    if (txn) txn->append_write_record(new WriteRecord(WType::DELETE_TUPLE, table, rid, *before));
    fh->delete_record(rid, ctx);
    delete_indexes(sm, table, *before, txn);
    if (ctx && ctx->txn_mgr_) ctx->txn_mgr_->publish_write(txn, table, rid, nullptr);
}
inline std::vector<TransactionManager::VisibleRow> scan(SmManager *sm, const std::string &table,
                                                        Context *ctx) {
    if (ctx && ctx->txn_mgr_) return ctx->txn_mgr_->scan_visible(ctx->txn_, table);
    lock_read(sm, table, ctx);
    std::vector<TransactionManager::VisibleRow> rows;
    auto *fh = sm->fhs_.at(table).get();
    for (RmScan scan(fh); !scan.is_end(); scan.next())
        rows.emplace_back(scan.rid(), *fh->get_record(scan.rid(), ctx));
    return rows;
}
}
