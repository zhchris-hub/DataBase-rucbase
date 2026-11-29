/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "watermark.h"
#include <algorithm>

void Watermark::AddTxn(timestamp_t ts) {
    std::lock_guard<std::mutex> guard(mutex_);
    ++readers_[ts];
}
void Watermark::RemoveTxn(timestamp_t ts) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto it = readers_.find(ts);
    if (it != readers_.end() && --it->second == 0) readers_.erase(it);
}
void Watermark::UpdateCommitTs(timestamp_t ts) {
    std::lock_guard<std::mutex> guard(mutex_);
    commit_ts_ = std::max(commit_ts_, ts);
}
timestamp_t Watermark::GetWatermark() {
    std::lock_guard<std::mutex> guard(mutex_);
    return readers_.empty() ? commit_ts_ : readers_.begin()->first;
}
