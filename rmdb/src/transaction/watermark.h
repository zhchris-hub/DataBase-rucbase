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

#include <map>
#include <mutex>
#include "common/config.h"

class Watermark {
    std::mutex mutex_;
    timestamp_t commit_ts_;
    std::map<timestamp_t, size_t> readers_;
public:
    explicit Watermark(timestamp_t ts) : commit_ts_(ts) {}
    void AddTxn(timestamp_t read_ts);
    void RemoveTxn(timestamp_t read_ts);
    void UpdateCommitTs(timestamp_t commit_ts);
    timestamp_t GetWatermark();
};
