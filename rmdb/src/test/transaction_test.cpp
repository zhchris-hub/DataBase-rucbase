#include "transaction_test_util.h"

namespace {
class TransactionTest : public TransactionTestEnvironment {};

TEST(LockManagerTest, CompatibilityUpgradeAndShrinking) {
    LockManager locks;
    Transaction first(1), second(2), third(3);
    EXPECT_TRUE(locks.lock_shared_on_table(&first, 5));
    EXPECT_TRUE(locks.lock_shared_on_table(&second, 5));
    EXPECT_THROW(locks.lock_exclusive_on_table(&first, 5), TransactionAbortException);
    EXPECT_TRUE(locks.unlock(&second, LockDataId(5, LockDataType::TABLE)));
    EXPECT_TRUE(locks.lock_exclusive_on_table(&first, 5));
    EXPECT_THROW(locks.lock_IS_on_table(&third, 5), TransactionAbortException);
    EXPECT_THROW(locks.lock_shared_on_table(&second, 6), TransactionAbortException);
    EXPECT_TRUE(locks.unlock(&first, LockDataId(5, LockDataType::TABLE)));
    EXPECT_TRUE(locks.lock_IS_on_table(&third, 5));
}

TEST(LockManagerTest, IntentLocksAndRowLocksRespectHierarchy) {
    LockManager locks;
    Transaction writer(1), reader(2), table_reader(3);
    Rid first{1, 0}, second{1, 1};
    EXPECT_TRUE(locks.lock_exclusive_on_record(&writer, first, 5));
    EXPECT_TRUE(locks.lock_shared_on_record(&reader, second, 5));
    EXPECT_THROW(locks.lock_shared_on_record(&reader, first, 5), TransactionAbortException);
    EXPECT_THROW(locks.lock_shared_on_table(&table_reader, 5), TransactionAbortException);
    EXPECT_TRUE(locks.lock_IS_on_table(&table_reader, 5));
}

TEST_F(TransactionTest, ReadLocksPreventDirtyReadsAndPhantomsUntilCommit) {
    auto *reader = begin();
    EXPECT_TRUE(rows(reader).empty());
    auto *writer = begin();
    EXPECT_THROW(insert(writer, 1, 10), TransactionAbortException);
    txns_->abort(writer, log_.get());
    txns_->commit(reader, log_.get());
    writer = begin();
    insert(writer, 1, 10);
    reader = begin();
    EXPECT_THROW(rows(reader), TransactionAbortException);
    txns_->abort(reader, log_.get());
    txns_->commit(writer, log_.get());
    reader = begin();
    EXPECT_EQ(rows(reader), (std::set<std::pair<int, int>>{{1, 10}}));
}

TEST_F(TransactionTest, AbortRestoresInsertUpdateDeleteAndAllIndexKeys) {
    auto *seed = begin();
    const auto first = insert(seed, 1, 10);
    const auto second = insert(seed, 2, 20);
    txns_->commit(seed, log_.get());
    auto *writer = begin();
    update(writer, first, 10, 100);
    erase(writer, second);
    insert(writer, 3, 30);
    EXPECT_EQ(writer->get_write_set()->size(), 3u);
    txns_->abort(writer, log_.get());
    EXPECT_EQ(writer->get_state(), TransactionState::ABORTED);
    EXPECT_TRUE(writer->get_lock_set()->empty());
    EXPECT_TRUE(writer->get_write_set()->empty());
    auto *reader = begin();
    EXPECT_EQ(rows(reader), (std::set<std::pair<int, int>>{{1, 10}, {2, 20}}));
    EXPECT_TRUE(indexed(1));
    EXPECT_TRUE(indexed(2));
    EXPECT_FALSE(indexed(10));
    EXPECT_FALSE(indexed(3));
    auto logs = log_->read_records();
    size_t compensations = 0;
    for (const auto &record : logs)
        if (record.log_tid_ == writer->get_transaction_id() && record.log_type_ == COMPENSATION) ++compensations;
    EXPECT_EQ(compensations, 3u);
}

TEST_F(TransactionTest, ConstraintFailureCanRollBackEarlierStatements) {
    auto *seed = begin();
    insert(seed, 1, 10);
    txns_->commit(seed, log_.get());
    auto *writer = begin();
    writer->set_txn_mode(true);
    insert(writer, 2, 20);
    EXPECT_THROW(insert(writer, 1, 99), RMDBError);
    txns_->abort(writer, log_.get());
    auto *reader = begin();
    EXPECT_EQ(rows(reader), (std::set<std::pair<int, int>>{{1, 10}}));
    EXPECT_FALSE(indexed(2));
}

TEST_F(TransactionTest, DdlRequiresAutocommitAndNoOtherActiveSnapshot) {
    auto *first = begin();
    auto *second = begin();
    EXPECT_THROW(txns_->prepare_ddl(first, log_.get()), RMDBError);
    txns_->abort(second, log_.get());
    first->set_txn_mode(true);
    EXPECT_THROW(txns_->prepare_ddl(first, log_.get()), RMDBError);
    first->set_txn_mode(false);
    {
        auto guard = txns_->mutation_guard();
        EXPECT_NO_THROW(txns_->prepare_ddl(first, log_.get()));
        EXPECT_NO_THROW(txns_->finish_ddl(first, log_.get()));
    }
    txns_->commit(first, log_.get());
    EXPECT_EQ(txns_->active_count(), 0u);
}

TEST_F(TransactionTest, RepeatedRollbackIsIdempotent) {
    auto *writer = begin();
    insert(writer, 1, 10);
    txns_->abort(writer, log_.get());
    const auto log_size = log_->read_records().size();
    txns_->abort(writer, log_.get());
    EXPECT_EQ(log_->read_records().size(), log_size);
    auto *reader = begin();
    EXPECT_TRUE(rows(reader).empty());
}

TEST_F(TransactionTest, FinishedSessionTransactionsCanBeReleased) {
    for (int i = 0; i < 100; ++i) {
        auto *txn = txns_->begin(nullptr, log_.get());
        const auto id = txn->get_transaction_id();
        EXPECT_THROW(txns_->release_transaction(id), RMDBError);
        txns_->commit(txn, log_.get());
        txns_->release_transaction(id);
        EXPECT_EQ(txns_->get_transaction(id), nullptr);
    }
    EXPECT_EQ(txns_->retained_transaction_count(), 0u);
}
}
