/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#pragma once

#include <mutex>
#include <unordered_map>
#include "transaction/transaction.h"

class LockManager {
    enum class LockMode { IS, IX, S, SIX, X };
    std::mutex latch_;
    std::unordered_map<LockDataId, std::unordered_map<txn_id_t, LockMode>> locks_;
    static bool compatible(LockMode requested, LockMode held);
    static LockMode combine(LockMode held, LockMode requested);
    bool acquire(Transaction *txn, const LockDataId &id, LockMode mode);
public:
    bool lock_shared_on_record(Transaction *txn, const Rid &rid, int fd);
    bool lock_exclusive_on_record(Transaction *txn, const Rid &rid, int fd);
    bool lock_shared_on_table(Transaction *txn, int fd);
    bool lock_exclusive_on_table(Transaction *txn, int fd);
    bool lock_IS_on_table(Transaction *txn, int fd);
    bool lock_IX_on_table(Transaction *txn, int fd);
    bool unlock(Transaction *txn, LockDataId id);
};
