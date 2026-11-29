#include "transaction_test_util.h"

namespace {
class MvccTest : public TransactionTestEnvironment {
    ConcurrencyMode mode() const override { return ConcurrencyMode::MVCC; }
};

TEST_F(MvccTest, SnapshotHidesUncommittedWritesAndKeepsOldCommittedValues) {
    auto *seed = begin();
    auto rid = insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *snapshot = begin();
    auto *writer = begin();
    update(writer, rid, 1, 20);
    insert(writer, 2, 30);
    EXPECT_EQ(rows(writer), (std::set<std::pair<int, int>>{{1, 20}, {2, 30}}));
    EXPECT_EQ(rows(snapshot), (std::set<std::pair<int, int>>{{1, 10}}));
    txns_->commit(writer, log_.get());
    EXPECT_EQ(rows(snapshot), (std::set<std::pair<int, int>>{{1, 10}}));
    auto *latest = begin();
    EXPECT_EQ(rows(latest), (std::set<std::pair<int, int>>{{1, 20}, {2, 30}}));
}

TEST_F(MvccTest, DeletedRowsAndReusedSlotsRemainVisibleToOlderSnapshots) {
    auto *seed = begin();
    auto old = insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *snapshot = begin();
    auto *writer = begin();
    erase(writer, old);
    EXPECT_TRUE(rows(writer).empty());
    EXPECT_EQ(rows(snapshot), (std::set<std::pair<int, int>>{{1, 10}}));
    auto replacement = insert(writer, 2, 20);
    EXPECT_EQ(replacement, old);
    txns_->commit(writer, log_.get());
    EXPECT_EQ(rows(snapshot), (std::set<std::pair<int, int>>{{1, 10}}));
    auto *latest = begin();
    EXPECT_EQ(rows(latest), (std::set<std::pair<int, int>>{{2, 20}}));
}

TEST_F(MvccTest, OldSnapshotCannotOverwriteNewerCommittedVersion) {
    auto *seed = begin();
    auto rid = insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *stale = begin();
    auto *writer = begin();
    update(writer, rid, 1, 20);
    EXPECT_THROW(update(stale, rid, 1, 30), TransactionAbortException);
    txns_->commit(writer, log_.get());
    EXPECT_THROW(update(stale, rid, 1, 30), TransactionAbortException);
    txns_->abort(stale, log_.get());
    auto *latest = begin();
    EXPECT_EQ(rows(latest), (std::set<std::pair<int, int>>{{1, 20}}));
}

TEST_F(MvccTest, VersionIdentityIncludesTableName) {
    table("others");
    auto *seed = begin();
    auto left = insert(seed, 1, 10);
    auto right = insert(seed, 1, 100, "others");
    ASSERT_EQ(left, right);
    txns_->commit(seed, log_.get());
    auto *snapshot = begin();
    auto *writer = begin();
    update(writer, left, 1, 20);
    update(writer, right, 1, 200, "others");
    txns_->commit(writer, log_.get());
    EXPECT_EQ(rows(snapshot), (std::set<std::pair<int, int>>{{1, 10}}));
    EXPECT_EQ(rows(snapshot, "others"), (std::set<std::pair<int, int>>{{1, 100}}));
}

TEST_F(MvccTest, AbortDiscardsPendingVersionAndRestoresIndexes) {
    auto *seed = begin();
    auto rid = insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *snapshot = begin();
    auto *writer = begin();
    update(writer, rid, 9, 90);
    insert(writer, 2, 20);
    txns_->abort(writer, log_.get());
    EXPECT_EQ(rows(snapshot), (std::set<std::pair<int, int>>{{1, 10}}));
    auto *latest = begin();
    EXPECT_EQ(rows(latest), (std::set<std::pair<int, int>>{{1, 10}}));
    EXPECT_TRUE(indexed(1));
    EXPECT_FALSE(indexed(9));
    EXPECT_FALSE(indexed(2));
}

TEST_F(MvccTest, IndexPlanCanReadHistoricalKeys) {
    auto *seed = begin();
    auto rid = insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *snapshot = begin();
    auto *writer = begin();
    update(writer, rid, 2, 20);
    txns_->commit(writer, log_.get());
    ASSERT_FALSE(indexed(1));
    auto ctx = context(snapshot);
    IndexScanExecutor scan(system_.get(), "items", {equal_id(1)}, {"id"}, &ctx);
    scan.beginTuple();
    ASSERT_FALSE(scan.is_end());
    auto record = scan.Next();
    int value;
    std::memcpy(&value, record->data + 4, 4);
    EXPECT_EQ(value, 10);
    scan.nextTuple();
    EXPECT_TRUE(scan.is_end());
}

TEST_F(MvccTest, WatermarkRetainsHistoryUntilLastOldReaderFinishes) {
    auto *seed = begin();
    auto rid = insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *first = begin();
    auto *second = begin();
    const auto old_read_ts = first->get_read_ts();
    for (int value : {20, 30, 40}) {
        auto *writer = begin();
        update(writer, rid, 1, value);
        txns_->commit(writer, log_.get());
    }
    EXPECT_EQ(txns_->GetWatermark(), old_read_ts);
    EXPECT_EQ(txns_->version_count(), 4u);
    txns_->commit(first, log_.get());
    EXPECT_EQ(txns_->GetWatermark(), old_read_ts);
    EXPECT_EQ(rows(second), (std::set<std::pair<int, int>>{{1, 10}}));
    txns_->commit(second, log_.get());
    EXPECT_EQ(txns_->active_count(), 0u);
    EXPECT_EQ(txns_->version_count(), 1u);
}
}
