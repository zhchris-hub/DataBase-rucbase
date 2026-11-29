#include <gtest/gtest.h>
#include <filesystem>
#include <array>
#include <limits>
#include <fstream>
#include <random>
#include <set>
#include <unistd.h>

#include "record/rm.h"
#include "system/sm.h"

namespace {
class FoundationTest : public ::testing::Test {
protected:
    std::filesystem::path original, temporary;
    std::unique_ptr<DiskManager> disk;
    std::unique_ptr<BufferPoolManager> buffer;
    std::unique_ptr<RmManager> records;
    std::unique_ptr<IxManager> indexes;
    std::unique_ptr<SmManager> system;

    void SetUp() override {
        original = std::filesystem::current_path();
        char path[] = "/tmp/rmdb-foundation-XXXXXX";
        auto* name = mkdtemp(path);
        ASSERT_NE(name, nullptr);
        temporary = name;
        std::filesystem::current_path(temporary);
        disk = std::make_unique<DiskManager>();
        buffer = std::make_unique<BufferPoolManager>(32, disk.get());
        records = std::make_unique<RmManager>(disk.get(), buffer.get());
        indexes = std::make_unique<IxManager>(disk.get(), buffer.get());
        system = std::make_unique<SmManager>(disk.get(), buffer.get(), records.get(), indexes.get());
        system->create_db("db");
        system->open_db("db");
    }
    void TearDown() override {
        system->close_db();
        system.reset();
        std::filesystem::current_path(original);
        std::filesystem::remove_all(temporary);
    }
    void create_table() {
        system->create_table("items", {{"id", TYPE_INT, 4}, {"value", TYPE_INT, 4}}, nullptr);
    }
    Rid insert(int id, int value) {
        int row[]{id, value};
        return system->fhs_.at("items")->insert_record(reinterpret_cast<const char*>(row), nullptr);
    }
};

TEST_F(FoundationTest, EmptyTableScan) {
    create_table();
    RmScan scan(system->fhs_.at("items").get());
    EXPECT_TRUE(scan.is_end());
}

TEST_F(FoundationTest, CreateIndexIncludesExistingRowsAndSurvivesReopen) {
    create_table();
    for (int i = 0; i < 700; ++i) insert(i, i * 10);
    system->create_index("items", {"id"}, nullptr);
    TabMeta copied = system->db_.get_table("items");
    ASSERT_EQ(copied.indexes.size(), 1u);
    EXPECT_TRUE(copied.cols[0].index);
    system->close_db();
    system->open_db("db");
    auto* index = system->ihs_.at("items_id.idx").get();
    for (int key = 0; key < 700; ++key) {
        std::vector<Rid> found;
        ASSERT_TRUE(index->get_value(reinterpret_cast<const char*>(&key), &found, nullptr));
        auto row = system->fhs_.at("items")->get_record(found.at(0), nullptr);
        int value;
        memcpy(&value, row->data + 4, 4);
        ASSERT_EQ(value, key * 10);
    }
    int beyond = 800;
    EXPECT_EQ(index->lower_bound(reinterpret_cast<const char*>(&beyond)), index->leaf_end());
    EXPECT_EQ(index->upper_bound(reinterpret_cast<const char*>(&beyond)), index->leaf_end());
}

TEST_F(FoundationTest, FailedUniqueIndexLeavesNoMetadataOrFile) {
    create_table();
    insert(7, 10);
    insert(7, 20);
    EXPECT_THROW(system->create_index("items", {"id"}, nullptr), RMDBError);
    EXPECT_TRUE(system->db_.get_table("items").indexes.empty());
    EXPECT_TRUE(system->ihs_.empty());
    EXPECT_FALSE(disk->is_file("items_id.idx"));
    system->create_index("items", {"value"}, nullptr);
    EXPECT_EQ(system->db_.get_table("items").indexes.size(), 1u);
}

TEST_F(FoundationTest, RejectDuplicateColumns) {
    EXPECT_THROW(system->create_table("bad", {{"id", TYPE_INT, 4}, {"id", TYPE_INT, 4}}, nullptr), RMDBError);
    EXPECT_FALSE(system->db_.is_table("bad"));
    create_table();
    EXPECT_THROW(system->create_index("items", {"id", "id"}, nullptr), RMDBError);
    EXPECT_TRUE(system->db_.get_table("items").indexes.empty());
}

TEST_F(FoundationTest, OversizedTableCannotWrapRecordLength) {
    const int large = std::numeric_limits<int>::max();
    EXPECT_THROW(system->create_table("wide", {{"a", TYPE_STRING, large},
                 {"b", TYPE_STRING, large}, {"c", TYPE_STRING, 6}}, nullptr), RMDBError);
    EXPECT_FALSE(system->db_.is_table("wide"));
    EXPECT_FALSE(disk->is_file("wide"));
}

TEST_F(FoundationTest, InvalidIndexHeaderDoesNotLeakFileDescriptor) {
    std::vector<ColMeta> columns{{"broken", "id", TYPE_INT, 4, 0, false}};
    indexes->create_index("broken", columns);
    {
        std::ofstream out("broken_id.idx", std::ios::binary | std::ios::trunc);
        out << "broken";
    }
    EXPECT_THROW(indexes->open_index("broken", columns), RMDBError);
    EXPECT_THROW(indexes->open_index("broken", columns), RMDBError);
    EXPECT_NO_THROW(indexes->destroy_index("broken", columns));
    indexes->create_index("broken", columns);
    auto handle = indexes->open_index("broken", columns);
    indexes->close_index(handle.get());
}

TEST_F(FoundationTest, IndexNamesCannotCollideAcrossTablesAndColumns) {
    system->create_table("a_b", {{"c", TYPE_INT, 4}}, nullptr);
    system->create_table("a", {{"b_c", TYPE_INT, 4}}, nullptr);
    system->create_index("a_b", {"c"}, nullptr);
    system->create_index("a", {"b_c"}, nullptr);
    EXPECT_EQ(system->ihs_.size(), 2u);
    system->close_db();
    system->open_db("db");
    EXPECT_EQ(system->ihs_.size(), 2u);
}

TEST_F(FoundationTest, FailedOpenRestoresWorkingDirectoryAndCanRetry) {
    create_table();
    system->close_db();
    std::filesystem::rename("db/items", "db/saved");
    EXPECT_THROW(system->open_db("db"), RMDBError);
    EXPECT_EQ(std::filesystem::current_path(), temporary);
    EXPECT_TRUE(system->fhs_.empty());
    system->close_db();
    std::filesystem::rename("db/saved", "db/items");
    EXPECT_NO_THROW(system->open_db("db"));
    EXPECT_TRUE(system->db_.is_table("items"));
}

TEST_F(FoundationTest, ReusedFileDescriptorDoesNotReadDroppedTablePages) {
    create_table();
    insert(42, 100);
    system->drop_table("items", nullptr);
    create_table();
    insert(9, 11);
    auto* file = system->fhs_.at("items").get();
    RmScan scan(file);
    ASSERT_FALSE(scan.is_end());
    auto row = file->get_record(scan.rid(), nullptr);
    int id;
    memcpy(&id, row->data, 4);
    EXPECT_EQ(id, 9);
    scan.next();
    EXPECT_TRUE(scan.is_end());
}

TEST_F(FoundationTest, BtreeSplitsMergesAndReopensWithSmallBuffer) {
    std::vector<ColMeta> columns{{"tree", "id", TYPE_INT, 4, 0, false},
                                 {"tree", "padding", TYPE_STRING, 200, 4, false}};
    indexes->create_index("tree", columns);
    auto tree = indexes->open_index("tree", columns);
    std::set<int> expected;
    auto key_bytes = [](int key) {
        std::array<char, 204> data{};
        memcpy(data.data(), &key, 4);
        return data;
    };
    auto verify = [&] {
        auto it = expected.begin();
        for (IxScan scan(tree.get(), tree->leaf_begin(), tree->leaf_end(), buffer.get()); !scan.is_end(); scan.next()) {
            ASSERT_NE(it, expected.end());
            EXPECT_EQ(scan.rid().page_no, *it + 1);
            ++it;
        }
        EXPECT_EQ(it, expected.end());
        for (int key : expected) {
            auto data = key_bytes(key);
            std::vector<Rid> found;
            ASSERT_TRUE(tree->get_value(data.data(), &found, nullptr)) << key;
            ASSERT_EQ(found.size(), 1u);
            EXPECT_EQ(found.front().page_no, key + 1);
        }
        auto data = key_bytes(4000);
        EXPECT_EQ(tree->lower_bound(data.data()), tree->leaf_end());
        EXPECT_EQ(tree->upper_bound(data.data()), tree->leaf_end());
    };
    for (int key = 0; key < 2000; ++key) {
        auto data = key_bytes(key);
        ASSERT_NE(tree->insert_entry(data.data(), {key + 1, 0}, nullptr), IX_NO_PAGE);
        expected.insert(key);
    }
    verify();
    std::mt19937 random(2026);
    for (int step = 0; step < 6000; ++step) {
        int key = random() % 3000;
        auto data = key_bytes(key);
        if (random() % 2) {
            bool inserted = expected.insert(key).second;
            EXPECT_EQ(tree->insert_entry(data.data(), {key + 1, 0}, nullptr) != IX_NO_PAGE, inserted);
        } else {
            bool erased = expected.erase(key) != 0;
            EXPECT_EQ(tree->delete_entry(data.data(), nullptr), erased);
        }
        if (step % 1000 == 0) {
            verify();
            indexes->close_index(tree.get());
            tree = indexes->open_index("tree", columns);
        }
    }
    verify();
    for (int key : expected) {
        auto data = key_bytes(key);
        ASSERT_TRUE(tree->delete_entry(data.data(), nullptr));
    }
    expected.clear();
    verify();
    indexes->close_index(tree.get());
    tree = indexes->open_index("tree", columns);
    for (int key = 0; key < 1000; ++key) {
        auto data = key_bytes(key);
        ASSERT_NE(tree->insert_entry(data.data(), {key + 1, 0}, nullptr), IX_NO_PAGE);
        expected.insert(key);
    }
    verify();
    indexes->close_index(tree.get());
}
}
