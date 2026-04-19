/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#undef NDEBUG

#define private public

#include "record/rm.h"
#include "storage/buffer_pool_manager.h"
#include "index/ix.h"
#include "system/sm.h"
#include "execution/executor_insert.h"
#include "execution/executor_delete.h"
#include "execution/executor_update.h"
#include "execution/executor_seq_scan.h"
#include "transaction/transaction.h"
#include "transaction/concurrency/lock_manager.h"
#include "recovery/log_manager.h"

#undef private

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <thread>  // NOLINT
#include <unordered_map>
#include <vector>

#include "gtest/gtest.h"
#include "replacer/lru_replacer.h"
#include "storage/disk_manager.h"
const std::string TEST_DB_NAME = "BufferPoolManagerTest_db";  // 以数据库名作为根目录
const std::string TEST_FILE_NAME = "basic";                   // 测试文件的名字
const std::string TEST_FILE_NAME_CCUR = "concurrency";        // 测试文件的名字
const std::string TEST_FILE_NAME_BIG = "bigdata";             // 测试文件的名字
constexpr int MAX_FILES = 32;
constexpr int MAX_PAGES = 128;
constexpr size_t TEST_BUFFER_POOL_SIZE = MAX_FILES * MAX_PAGES;

// 创建BufferPoolManager
auto disk_manager = std::make_unique<DiskManager>();
auto buffer_pool_manager = std::make_unique<BufferPoolManager>(TEST_BUFFER_POOL_SIZE, disk_manager.get());

std::unordered_map<int, char *> mock;  // fd -> buffer

char *mock_get_page(int fd, int page_no) { return &mock[fd][page_no * PAGE_SIZE]; }

void check_disk(int fd, int page_no) {
    char buf[PAGE_SIZE];
    disk_manager->read_page(fd, page_no, buf, PAGE_SIZE);
    char *mock_buf = mock_get_page(fd, page_no);
    assert(memcmp(buf, mock_buf, PAGE_SIZE) == 0);
}

void check_disk_all() {
    for (auto &file : mock) {
        int fd = file.first;
        for (int page_no = 0; page_no < MAX_PAGES; page_no++) {
            check_disk(fd, page_no);
        }
    }
}

void check_cache(int fd, int page_no) {
    Page *page = buffer_pool_manager->fetch_page(PageId{fd, page_no});
    char *mock_buf = mock_get_page(fd, page_no);  // &mock[fd][page_no * PAGE_SIZE];
    assert(memcmp(page->get_data(), mock_buf, PAGE_SIZE) == 0);
    buffer_pool_manager->unpin_page(PageId{fd, page_no}, false);
}

void check_cache_all() {
    for (auto &file : mock) {
        int fd = file.first;
        for (int page_no = 0; page_no < MAX_PAGES; page_no++) {
            check_cache(fd, page_no);
        }
    }
}

void rand_buf(int size, char *buf) {
    for (int i = 0; i < size; i++) {
        int rand_ch = rand() & 0xff;
        buf[i] = rand_ch;
    }
}

int rand_fd() {
    assert(mock.size() == MAX_FILES);
    int fd_idx = rand() % MAX_FILES;
    auto it = mock.begin();
    for (int i = 0; i < fd_idx; i++) {
        it++;
    }
    return it->first;
}

struct rid_hash_t {
    size_t operator()(const Rid &rid) const { return (rid.page_no << 16) | rid.slot_no; }
};

struct rid_equal_t {
    bool operator()(const Rid &x, const Rid &y) const { return x.page_no == y.page_no && x.slot_no == y.slot_no; }
};

void check_equal(const RmFileHandle *file_handle,
                 const std::unordered_map<Rid, std::string, rid_hash_t, rid_equal_t> &mock) {
    // Test all records
    for (auto &entry : mock) {
        Rid rid = entry.first;
        auto mock_buf = (char *)entry.second.c_str();
        auto rec = file_handle->get_record(rid, nullptr);
        assert(memcmp(mock_buf, rec->data, file_handle->file_hdr_.record_size) == 0);
    }
    // Randomly get record
    for (int i = 0; i < 10; i++) {
        Rid rid = {.page_no = 1 + rand() % (file_handle->file_hdr_.num_pages - 1),
                   .slot_no = rand() % file_handle->file_hdr_.num_records_per_page};
        bool mock_exist = mock.count(rid) > 0;
        bool rm_exist = file_handle->is_record(rid);
        assert(rm_exist == mock_exist);
    }
    // Test RM scan
    size_t num_records = 0;
    for (RmScan scan(file_handle); !scan.is_end(); scan.next()) {
        assert(mock.count(scan.rid()) > 0);
        auto rec = file_handle->get_record(scan.rid(), nullptr);
        assert(memcmp(rec->data, mock.at(scan.rid()).c_str(), file_handle->file_hdr_.record_size) == 0);
        num_records++;
    }
    assert(num_records == mock.size());
}

// std::cout can call this, for example: std::cout << rid
std::ostream &operator<<(std::ostream &os, const Rid &rid) {
    return os << '(' << rid.page_no << ", " << rid.slot_no << ')';
}

/** 注意：每个测试点只测试了单个文件！
 * 对于每个测试点，先创建和进入目录TEST_DB_NAME
 * 然后在此目录下创建和打开文件TEST_FILE_NAME_BIG，记录其文件描述符fd */

class BigStorageTest : public ::testing::Test {
   public:
    std::unique_ptr<DiskManager> disk_manager_;
    int fd_ = -1;  // 此文件描述符为disk_manager_->open_file的返回值

   public:
    // This function is called before every test.
    void SetUp() override {
        ::testing::Test::SetUp();
        // For each test, we create a new DiskManager
        disk_manager_ = std::make_unique<DiskManager>();
        // 如果测试目录不存在，则先创建测试目录
        if (!disk_manager_->is_dir(TEST_DB_NAME)) {
            disk_manager_->create_dir(TEST_DB_NAME);
        }
        assert(disk_manager_->is_dir(TEST_DB_NAME));
        // 进入测试目录
        if (chdir(TEST_DB_NAME.c_str()) < 0) {
            throw UnixError();
        }
        // 如果测试文件存在，则先删除原文件（最后留下来的文件存的是最后一个测试点的数据）
        if (disk_manager_->is_file(TEST_FILE_NAME_BIG)) {
            disk_manager_->destroy_file(TEST_FILE_NAME_BIG);
        }
        // 创建测试文件
        disk_manager_->create_file(TEST_FILE_NAME_BIG);
        assert(disk_manager_->is_file(TEST_FILE_NAME_BIG));
        // 打开测试文件
        fd_ = disk_manager_->open_file(TEST_FILE_NAME_BIG);
        assert(fd_ != -1);
    }

    // This function is called after every test.
    void TearDown() override {
        disk_manager_->close_file(fd_);
        // disk_manager_->destroy_file(TEST_FILE_NAME_BIG);  // you can choose to delete the file

        // 返回上一层目录
        if (chdir("..") < 0) {
            throw UnixError();
        }
        assert(disk_manager_->is_dir(TEST_DB_NAME));
    };
};

TEST(LRUReplacerTest, SampleTest) {
    LRUReplacer lru_replacer(7);

    // Scenario: unpin six elements, i.e. add them to the replacer.
    lru_replacer.unpin(1);
    lru_replacer.unpin(2);
    lru_replacer.unpin(3);
    lru_replacer.unpin(4);
    lru_replacer.unpin(5);
    lru_replacer.unpin(6);
    lru_replacer.unpin(1);
    EXPECT_EQ(6, lru_replacer.Size());

    // Scenario: get three victims from the lru.
    int value;
    lru_replacer.victim(&value);
    EXPECT_EQ(1, value);
    lru_replacer.victim(&value);
    EXPECT_EQ(2, value);
    lru_replacer.victim(&value);
    EXPECT_EQ(3, value);

    // Scenario: pin elements in the replacer.
    // Note that 3 has already been victimized, so pinning 3 should have no effect.
    lru_replacer.pin(3);
    lru_replacer.pin(4);
    EXPECT_EQ(2, lru_replacer.Size());

    // Scenario: unpin 4. We expect that the reference bit of 4 will be set to 1.
    lru_replacer.unpin(4);

    // Scenario: continue looking for victims. We expect these victims.
    lru_replacer.victim(&value);
    EXPECT_EQ(5, value);
    lru_replacer.victim(&value);
    EXPECT_EQ(6, value);
    lru_replacer.victim(&value);
    EXPECT_EQ(4, value);
}

/** 注意：每个测试点只测试了单个文件！
 * 对于每个测试点，先创建和进入目录TEST_DB_NAME
 * 然后在此目录下创建和打开文件TEST_FILE_NAME，记录其文件描述符fd */
class BufferPoolManagerTest : public ::testing::Test {
   public:
    std::unique_ptr<DiskManager> disk_manager_;
    int fd_ = -1;  // 此文件描述符为disk_manager_->open_file的返回值

   public:
    // This function is called before every test.
    void SetUp() override {
        ::testing::Test::SetUp();
        // For each test, we create a new DiskManager
        disk_manager_ = std::make_unique<DiskManager>();
        // 如果测试目录不存在，则先创建测试目录
        if (!disk_manager_->is_dir(TEST_DB_NAME)) {
            disk_manager_->create_dir(TEST_DB_NAME);
        }
        assert(disk_manager_->is_dir(TEST_DB_NAME));
        // 进入测试目录
        if (chdir(TEST_DB_NAME.c_str()) < 0) {
            throw UnixError();
        }
        // 如果测试文件存在，则先删除原文件（最后留下来的文件存的是最后一个测试点的数据）
        if (disk_manager_->is_file(TEST_FILE_NAME)) {
            disk_manager_->destroy_file(TEST_FILE_NAME);
        }
        // 创建测试文件
        disk_manager_->create_file(TEST_FILE_NAME);
        assert(disk_manager_->is_file(TEST_FILE_NAME));
        // 打开测试文件
        fd_ = disk_manager_->open_file(TEST_FILE_NAME);
        assert(fd_ != -1);
    }

    // This function is called after every test.
    void TearDown() override {
        disk_manager_->close_file(fd_);
        // disk_manager_->destroy_file(TEST_FILE_NAME);  // you can choose to delete the file

        // 返回上一层目录
        if (chdir("..") < 0) {
            throw UnixError();
        }
        assert(disk_manager_->is_dir(TEST_DB_NAME));
    };
};

// NOLINTNEXTLINE
TEST_F(BufferPoolManagerTest, SampleTest) {
    // create BufferPoolManager
    const size_t buffer_pool_size = 10;
    auto disk_manager = BufferPoolManagerTest::disk_manager_.get();
    auto bpm = std::make_unique<BufferPoolManager>(buffer_pool_size, disk_manager);
    // create tmp PageId
    int fd = BufferPoolManagerTest::fd_;
    PageId page_id_temp = {.fd = fd, .page_no = INVALID_PAGE_ID};
    auto *page0 = bpm->new_page(&page_id_temp);

    // Scenario: The buffer pool is empty. We should be able to create a new page.
    ASSERT_NE(nullptr, page0);
    EXPECT_EQ(0, page_id_temp.page_no);

    // Scenario: Once we have a page, we should be able to read and write content.
    snprintf(page0->get_data(), sizeof(page0->get_data()), "Hello");
    EXPECT_EQ(0, strcmp(page0->get_data(), "Hello"));

    // Scenario: We should be able to create new pages until we fill up the buffer pool.
    for (size_t i = 1; i < buffer_pool_size; ++i) {
        EXPECT_NE(nullptr, bpm->new_page(&page_id_temp));
    }

    // Scenario: Once the buffer pool is full, we should not be able to create any new pages.
    for (size_t i = buffer_pool_size; i < buffer_pool_size * 2; ++i) {
        EXPECT_EQ(nullptr, bpm->new_page(&page_id_temp));
    }

    // Scenario: After unpinning pages {0, 1, 2, 3, 4} and pinning another 4 new pages,
    // there would still be one cache frame left for reading page 0.
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(true, bpm->unpin_page(PageId{fd, i}, true));
    }
    for (int i = 0; i < 4; ++i) {
        EXPECT_NE(nullptr, bpm->new_page(&page_id_temp));
    }

    // Scenario: We should be able to fetch the data we wrote a while ago.
    page0 = bpm->fetch_page(PageId{fd, 0});
    EXPECT_EQ(0, strcmp(page0->get_data(), "Hello"));
    EXPECT_EQ(true, bpm->unpin_page(PageId{fd, 0}, true));
    // new_page again, and now all buffers are pinned. Page 0 would be failed to fetch.
    EXPECT_NE(nullptr, bpm->new_page(&page_id_temp));
    EXPECT_EQ(nullptr, bpm->fetch_page(PageId{fd, 0}));

    bpm->flush_all_pages(fd);
}

/** 注意：每个测试点只测试了单个文件！
 * 对于每个测试点，先创建和进入目录TEST_DB_NAME
 * 然后在此目录下创建和打开文件TEST_FILE_NAME_CCUR，记录其文件描述符fd */

// Add by jiawen
class BufferPoolManagerConcurrencyTest : public ::testing::Test {
   public:
    std::unique_ptr<DiskManager> disk_manager_;
    int fd_ = -1;  // 此文件描述符为disk_manager_->open_file的返回值

   public:
    // This function is called before every test.
    void SetUp() override {
        ::testing::Test::SetUp();
        // For each test, we create a new DiskManager
        disk_manager_ = std::make_unique<DiskManager>();
        // 如果测试目录不存在，则先创建测试目录
        if (!disk_manager_->is_dir(TEST_DB_NAME)) {
            disk_manager_->create_dir(TEST_DB_NAME);
        }
        assert(disk_manager_->is_dir(TEST_DB_NAME));
        // 进入测试目录
        if (chdir(TEST_DB_NAME.c_str()) < 0) {
            throw UnixError();
        }
        // 如果测试文件存在，则先删除原文件（最后留下来的文件存的是最后一个测试点的数据）
        if (disk_manager_->is_file(TEST_FILE_NAME_CCUR)) {
            disk_manager_->destroy_file(TEST_FILE_NAME_CCUR);
        }
        // 创建测试文件
        disk_manager_->create_file(TEST_FILE_NAME_CCUR);
        assert(disk_manager_->is_file(TEST_FILE_NAME_CCUR));
        // 打开测试文件
        fd_ = disk_manager_->open_file(TEST_FILE_NAME_CCUR);
        assert(fd_ != -1);
    }

    // This function is called after every test.
    void TearDown() override {
        disk_manager_->close_file(fd_);
        // disk_manager_->destroy_file(TEST_FILE_NAME_CCUR);  // you can choose to delete the file

        // 返回上一层目录
        if (chdir("..") < 0) {
            throw UnixError();
        }
        assert(disk_manager_->is_dir(TEST_DB_NAME));
    };
};

TEST_F(BufferPoolManagerConcurrencyTest, ConcurrencyTest) {
    const int num_threads = 5;
    const int num_runs = 50;

    // get fd
    int fd = BufferPoolManagerConcurrencyTest::fd_;

    for (int run = 0; run < num_runs; run++) {
        // create BufferPoolManager
        auto disk_manager = BufferPoolManagerConcurrencyTest::disk_manager_.get();
        std::shared_ptr<BufferPoolManager> bpm{new BufferPoolManager(50, disk_manager)};

        std::vector<std::thread> threads;
        for (int tid = 0; tid < num_threads; tid++) {
            threads.push_back(std::thread([&bpm, fd]() {  // NOLINT
                PageId temp_page_id = {.fd = fd, .page_no = INVALID_PAGE_ID};
                std::vector<PageId> page_ids;
                for (int i = 0; i < 10; i++) {
                    auto new_page = bpm->new_page(&temp_page_id);
                    EXPECT_NE(nullptr, new_page);
                    ASSERT_NE(nullptr, new_page);
                    strcpy(new_page->get_data(), std::to_string(temp_page_id.page_no).c_str());  // NOLINT
                    page_ids.push_back(temp_page_id);
                }
                for (int i = 0; i < 10; i++) {
                    EXPECT_EQ(1, bpm->unpin_page(page_ids[i], true));
                }
                for (int j = 0; j < 10; j++) {
                    auto page = bpm->fetch_page(page_ids[j]);
                    EXPECT_NE(nullptr, page);
                    ASSERT_NE(nullptr, page);
                    EXPECT_EQ(0, std::strcmp(std::to_string(page_ids[j].page_no).c_str(), (page->get_data())));
                    EXPECT_EQ(1, bpm->unpin_page(page_ids[j], true));
                }
                for (int j = 0; j < 10; j++) {
                    EXPECT_EQ(1, bpm->delete_page(page_ids[j]));
                }
                bpm->flush_all_pages(fd);  // add this test by jiawen
            }));
        }  // end loop tid=[0,num_threads)

        for (int i = 0; i < num_threads; i++) {
            threads[i].join();
        }
    }  // end loop run=[0,num_runs)
}

// TODO: fix detected memory leaks found by Google Test
TEST(StorageTest, SimpleTest) {
    srand((unsigned)time(nullptr));

    /** Test disk_manager */
    std::vector<std::string> filenames(MAX_FILES);  // MAX_FILES=32
    std::unordered_map<int, std::string> fd2name;
    for (size_t i = 0; i < filenames.size(); i++) {
        auto &filename = filenames[i];
        filename = std::to_string(i) + ".txt";
        if (disk_manager->is_file(filename)) {
            disk_manager->destroy_file(filename);
        }
        // open without create
        try {
            disk_manager->open_file(filename);
            assert(false);
        } catch (const FileNotFoundError &e) {
        }

        disk_manager->create_file(filename);
        assert(disk_manager->is_file(filename));
        try {
            disk_manager->create_file(filename);
            assert(false);
        } catch (const FileExistsError &e) {
        }

        // open file
        int fd = disk_manager->open_file(filename);
        char *tmp = new char[PAGE_SIZE * MAX_PAGES];  // TODO: fix error in detected memory leaks

        mock[fd] = tmp;
        fd2name[fd] = filename;

        disk_manager->set_fd2pageno(fd, 0);  // diskmanager在fd对应的文件中从0开始分配page_no
    }

    /** Test buffer_pool_manager*/
    int num_pages = 0;
    char init_buf[PAGE_SIZE];
    for (auto &fh : mock) {
        int fd = fh.first;
        for (page_id_t i = 0; i < MAX_PAGES; i++) {
            rand_buf(PAGE_SIZE, init_buf);  // 将init_buf填充PAGE_SIZE个字节的随机数据

            PageId tmp_page_id = {.fd = fd, .page_no = INVALID_PAGE_ID};
            Page *page = buffer_pool_manager->new_page(&tmp_page_id);
            int page_no = tmp_page_id.page_no;
            assert(page_no != INVALID_PAGE_ID);
            assert(page_no == i);

            memcpy(page->get_data(), init_buf, PAGE_SIZE);
            buffer_pool_manager->unpin_page(PageId{fd, page_no}, true);

            char *mock_buf = mock_get_page(fd, page_no);  // &mock[fd][page_no * PAGE_SIZE]
            memcpy(mock_buf, init_buf, PAGE_SIZE);

            num_pages++;

            check_cache(fd, page_no);  // 调用了fetch_page, unpin_page
        }
    }
    check_cache_all();

    assert(num_pages == TEST_BUFFER_POOL_SIZE);

    /** Test flush_all_pages() */
    // Flush and test disk
    for (auto &entry : fd2name) {
        int fd = entry.first;
        buffer_pool_manager->flush_all_pages(fd);
        for (int page_no = 0; page_no < MAX_PAGES; page_no++) {
            check_disk(fd, page_no);
        }
    }
    check_disk_all();

    for (int r = 0; r < 10000; r++) {
        int fd = rand_fd();
        int page_no = rand() % MAX_PAGES;
        // fetch page
        Page *page = buffer_pool_manager->fetch_page(PageId{fd, page_no});
        char *mock_buf = mock_get_page(fd, page_no);
        assert(memcmp(page->get_data(), mock_buf, PAGE_SIZE) == 0);

        // modify
        rand_buf(PAGE_SIZE, init_buf);
        memcpy(page->get_data(), init_buf, PAGE_SIZE);
        memcpy(mock_buf, init_buf, PAGE_SIZE);

        buffer_pool_manager->unpin_page(page->get_page_id(), true);
        // BufferPool::mark_dirty(page);

        // flush
        if (rand() % 10 == 0) {
            buffer_pool_manager->flush_page(page->get_page_id());
            check_disk(fd, page_no);
        }
        // flush entire file
        if (rand() % 100 == 0) {
            buffer_pool_manager->flush_all_pages(fd);
        }
        // re-open file
        if (rand() % 100 == 0) {
            disk_manager->close_file(fd);
            auto filename = fd2name[fd];
            char *buf = mock[fd];
            fd2name.erase(fd);
            mock.erase(fd);
            int new_fd = disk_manager->open_file(filename);
            mock[new_fd] = buf;
            fd2name[new_fd] = filename;
        }
        // assert equal in cache
        check_cache(fd, page_no);
    }
    check_cache_all();

    for (auto &entry : fd2name) {
        int fd = entry.first;
        buffer_pool_manager->flush_all_pages(fd);
        for (int page_no = 0; page_no < MAX_PAGES; page_no++) {
            check_disk(fd, page_no);
        }
    }
    check_disk_all();

    // close and destroy files
    for (auto &entry : fd2name) {
        int fd = entry.first;
        auto &filename = entry.second;
        disk_manager->close_file(fd);
        disk_manager->destroy_file(filename);
        try {
            disk_manager->destroy_file(filename);
            assert(false);
        } catch (const FileNotFoundError &e) {
        }
    }
}

TEST(RecordManagerTest, SimpleTest) {
    srand((unsigned)time(nullptr));

    // 创建RmManager类的对象rm_manager
    auto disk_manager = std::make_unique<DiskManager>();
    auto buffer_pool_manager = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager.get());
    auto rm_manager = std::make_unique<RmManager>(disk_manager.get(), buffer_pool_manager.get());

    std::unordered_map<Rid, std::string, rid_hash_t, rid_equal_t> mock;

    std::string filename = "abc.txt";

    int record_size = 4 + rand() % 256;  // 元组大小随便设置，只要不超过RM_MAX_RECORD_SIZE
    // test files
    {
        // 删除残留的同名文件
        if (disk_manager->is_file(filename)) {
            disk_manager->destroy_file(filename);
        }
        // 将file header写入到磁盘中的filename文件
        rm_manager->create_file(filename, record_size);
        // 将磁盘中的filename文件读出到内存中的file handle的file header
        std::unique_ptr<RmFileHandle> file_handle = rm_manager->open_file(filename);
        // 检查filename文件在内存中的file header的参数
        assert(file_handle->file_hdr_.record_size == record_size);
        assert(file_handle->file_hdr_.first_free_page_no == RM_NO_PAGE);
        assert(file_handle->file_hdr_.num_pages == 1);

        int max_bytes = file_handle->file_hdr_.record_size * file_handle->file_hdr_.num_records_per_page +
                        file_handle->file_hdr_.bitmap_size + (int)sizeof(RmPageHdr);
        assert(max_bytes <= PAGE_SIZE);
        int rand_val = rand();
        file_handle->file_hdr_.num_pages = rand_val;
        rm_manager->close_file(file_handle.get());

        // reopen file
        file_handle = rm_manager->open_file(filename);
        assert(file_handle->file_hdr_.num_pages == rand_val);
        rm_manager->close_file(file_handle.get());
        rm_manager->destroy_file(filename);
    }
    // test pages
    rm_manager->create_file(filename, record_size);
    auto file_handle = rm_manager->open_file(filename);

    char write_buf[PAGE_SIZE];
    size_t add_cnt = 0;
    size_t upd_cnt = 0;
    size_t del_cnt = 0;
    for (int round = 0; round < 1000; round++) {
        double insert_prob = 1. - mock.size() / 250.;
        double dice = rand() * 1. / RAND_MAX;
        if (mock.empty() || dice < insert_prob) {
            rand_buf(file_handle->file_hdr_.record_size, write_buf);
            Rid rid = file_handle->insert_record(write_buf, nullptr);
            mock[rid] = std::string((char *)write_buf, file_handle->file_hdr_.record_size);
            add_cnt++;
            //            std::cout << "insert " << rid << '\n'; // operator<<(cout,rid)
        } else {
            // update or erase random rid
            int rid_idx = rand() % mock.size();
            auto it = mock.begin();
            for (int i = 0; i < rid_idx; i++) {
                it++;
            }
            auto rid = it->first;
            if (rand() % 2 == 0) {
                // update
                rand_buf(file_handle->file_hdr_.record_size, write_buf);
                file_handle->update_record(rid, write_buf, nullptr);
                mock[rid] = std::string((char *)write_buf, file_handle->file_hdr_.record_size);
                upd_cnt++;
                //                std::cout << "update " << rid << '\n';
            } else {
                // erase
                file_handle->delete_record(rid, nullptr);
                mock.erase(rid);
                del_cnt++;
                //                std::cout << "delete " << rid << '\n';
            }
        }
        // Randomly re-open file
        if (round % 50 == 0) {
            rm_manager->close_file(file_handle.get());
            file_handle = rm_manager->open_file(filename);
        }
        check_equal(file_handle.get(), mock);
    }
    assert(mock.size() == add_cnt - del_cnt);
    std::cout << "insert " << add_cnt << '\n' << "delete " << del_cnt << '\n' << "update " << upd_cnt << '\n';
    // clean up
    rm_manager->close_file(file_handle.get());
    rm_manager->destroy_file(filename);
}

/** ==============================================
 *  B+树索引测试
 *  ============================================== */

TEST(IndexTest, BasicInsertAndSearch) {
    // 创建独立的 DiskManager 和 BufferPoolManager
    auto disk_manager = std::make_unique<DiskManager>();
    auto buffer_pool_manager = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager.get());
    auto ix_manager = std::make_unique<IxManager>(disk_manager.get(), buffer_pool_manager.get());

    std::string filename = "index_test_table";
    // 定义索引列：单个 int 列
    std::vector<ColMeta> index_cols = {{
        .tab_name = filename,
        .name = "id",
        .type = TYPE_INT,
        .len = (int)sizeof(int),
        .offset = 0,
        .index = false,
    }};

    std::string ix_name = ix_manager->get_index_name(filename, index_cols);

    // 清理可能残留的索引文件
    if (disk_manager->is_file(ix_name)) {
        disk_manager->destroy_file(ix_name);
    }

    // 创建索引文件并打开
    ix_manager->create_index(filename, index_cols);
    auto ih = ix_manager->open_index(filename, index_cols);

    int num_keys = 100;

    // ========== 测试1: 顺序插入 ==========
    std::cout << "[IndexTest] Inserting " << num_keys << " keys..." << std::endl;
    for (int i = 0; i < num_keys; i++) {
        int key = i;
        Rid rid = {.page_no = i, .slot_no = i};
        ih->insert_entry((const char *)&key, rid, nullptr);
    }
    std::cout << "[IndexTest] Insert done." << std::endl;

    // ========== 测试2: 逐个查找，验证每个 key 都能找到 ==========
    std::cout << "[IndexTest] Searching all keys..." << std::endl;
    for (int i = 0; i < num_keys; i++) {
        int key = i;
        std::vector<Rid> result;
        bool found = ih->get_value((const char *)&key, &result, nullptr);
        ASSERT_TRUE(found) << "Key " << i << " not found!";
        ASSERT_EQ(result.size(), 1);
        EXPECT_EQ(result[0].page_no, i);
        EXPECT_EQ(result[0].slot_no, i);
    }
    std::cout << "[IndexTest] Search done." << std::endl;

    // ========== 测试3: 查找不存在的 key ==========
    {
        int key = num_keys + 100;
        std::vector<Rid> result;
        bool found = ih->get_value((const char *)&key, &result, nullptr);
        EXPECT_FALSE(found) << "Should not find key " << key;
    }

    // ========== 测试4: lower_bound / upper_bound 范围扫描 ==========
    std::cout << "[IndexTest] Testing scan [10, 20)..." << std::endl;
    {
        int lower_key = 10;
        int upper_key = 20;
        Iid lower_iid = ih->lower_bound((const char *)&lower_key);
        Iid upper_iid = ih->lower_bound((const char *)&upper_key);

        IxScan scan(ih.get(), lower_iid, upper_iid, buffer_pool_manager.get());
        int count = 0;
        int expected_key = lower_key;
        while (!scan.is_end()) {
            Rid rid = scan.rid();
            EXPECT_EQ(rid.page_no, expected_key) << "Scan mismatch at key " << expected_key;
            expected_key++;
            count++;
            scan.next();
        }
        EXPECT_EQ(count, 10) << "Scan [10, 20) should return 10 entries";
    }
    std::cout << "[IndexTest] Scan done." << std::endl;

    // ========== 测试5: 全表扫描 ==========
    std::cout << "[IndexTest] Testing full scan..." << std::endl;
    {
        Iid begin = ih->leaf_begin();
        Iid end = ih->leaf_end();
        IxScan scan(ih.get(), begin, end, buffer_pool_manager.get());
        int count = 0;
        int expected_key = 0;
        while (!scan.is_end()) {
            Rid rid = scan.rid();
            EXPECT_EQ(rid.page_no, expected_key);
            expected_key++;
            count++;
            scan.next();
        }
        EXPECT_EQ(count, num_keys) << "Full scan should return " << num_keys << " entries";
    }
    std::cout << "[IndexTest] Full scan done." << std::endl;

    // ========== 测试6: 删除部分 key ==========
    std::cout << "[IndexTest] Deleting even keys..." << std::endl;
    for (int i = 0; i < num_keys; i += 2) {
        int key = i;
        bool deleted = ih->delete_entry((const char *)&key, nullptr);
        ASSERT_TRUE(deleted) << "Failed to delete key " << i;
    }
    std::cout << "[IndexTest] Delete done." << std::endl;

    // ========== 测试7: 验证删除后的查找 ==========
    std::cout << "[IndexTest] Verifying after deletion..." << std::endl;
    for (int i = 0; i < num_keys; i++) {
        int key = i;
        std::vector<Rid> result;
        bool found = ih->get_value((const char *)&key, &result, nullptr);
        if (i % 2 == 0) {
            EXPECT_FALSE(found) << "Key " << i << " should have been deleted";
        } else {
            EXPECT_TRUE(found) << "Key " << i << " should still exist";
        }
    }

    // ========== 测试8: 删除后全表扫描，应该只剩奇数 key ==========
    {
        Iid begin = ih->leaf_begin();
        Iid end = ih->leaf_end();
        IxScan scan(ih.get(), begin, end, buffer_pool_manager.get());
        int count = 0;
        while (!scan.is_end()) {
            Rid rid = scan.rid();
            EXPECT_EQ(rid.page_no % 2, 1) << "After deleting evens, found even key";
            count++;
            scan.next();
        }
        EXPECT_EQ(count, num_keys / 2) << "Should have " << num_keys / 2 << " odd keys left";
    }
    std::cout << "[IndexTest] All checks passed!" << std::endl;

    // 清理
    ix_manager->close_index(ih.get());
    ix_manager->destroy_index(filename, index_cols);
}

TEST(IndexTest, ReverseInsert) {
    auto disk_manager = std::make_unique<DiskManager>();
    auto buffer_pool_manager = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager.get());
    auto ix_manager = std::make_unique<IxManager>(disk_manager.get(), buffer_pool_manager.get());

    std::string filename = "index_test_reverse";
    std::vector<ColMeta> index_cols = {{
        .tab_name = filename,
        .name = "id",
        .type = TYPE_INT,
        .len = (int)sizeof(int),
        .offset = 0,
        .index = false,
    }};

    std::string ix_name = ix_manager->get_index_name(filename, index_cols);
    if (disk_manager->is_file(ix_name)) {
        disk_manager->destroy_file(ix_name);
    }

    ix_manager->create_index(filename, index_cols);
    auto ih = ix_manager->open_index(filename, index_cols);

    int num_keys = 200;

    // 逆序插入
    std::cout << "[IndexTest] Reverse inserting " << num_keys << " keys..." << std::endl;
    for (int i = num_keys - 1; i >= 0; i--) {
        int key = i;
        Rid rid = {.page_no = i, .slot_no = i};
        ih->insert_entry((const char *)&key, rid, nullptr);
    }

    // 全表扫描，验证顺序
    Iid begin = ih->leaf_begin();
    Iid end = ih->leaf_end();
    IxScan scan(ih.get(), begin, end, buffer_pool_manager.get());
    int count = 0;
    int expected = 0;
    while (!scan.is_end()) {
        Rid rid = scan.rid();
        EXPECT_EQ(rid.page_no, expected) << "Reverse insert: order mismatch at position " << count;
        expected++;
        count++;
        scan.next();
    }
    EXPECT_EQ(count, num_keys);
    std::cout << "[IndexTest] Reverse insert test passed!" << std::endl;

    ix_manager->close_index(ih.get());
    ix_manager->destroy_index(filename, index_cols);
}

TEST(IndexTest, RandomInsertDeleteSearch) {
    srand((unsigned)time(nullptr));
    auto disk_manager = std::make_unique<DiskManager>();
    auto buffer_pool_manager = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager.get());
    auto ix_manager = std::make_unique<IxManager>(disk_manager.get(), buffer_pool_manager.get());

    std::string filename = "index_test_random";
    std::vector<ColMeta> index_cols = {{
        .tab_name = filename,
        .name = "id",
        .type = TYPE_INT,
        .len = (int)sizeof(int),
        .offset = 0,
        .index = false,
    }};

    std::string ix_name = ix_manager->get_index_name(filename, index_cols);
    if (disk_manager->is_file(ix_name)) {
        disk_manager->destroy_file(ix_name);
    }

    ix_manager->create_index(filename, index_cols);
    auto ih = ix_manager->open_index(filename, index_cols);

    // 用 set 记录当前索引中的 key
    std::set<int> keys_in_index;
    int num_rounds = 500;

    std::cout << "[IndexTest] Random insert/delete " << num_rounds << " rounds..." << std::endl;
    for (int round = 0; round < num_rounds; round++) {
        double dice = rand() * 1.0 / RAND_MAX;
        double insert_prob = 1.0 - keys_in_index.size() / 300.0;

        if (keys_in_index.empty() || dice < insert_prob) {
            // 插入一个随机 key
            int key = rand() % 10000;
            if (keys_in_index.count(key) == 0) {
                Rid rid = {.page_no = key, .slot_no = key};
                ih->insert_entry((const char *)&key, rid, nullptr);
                keys_in_index.insert(key);
            }
        } else {
            // 随机删除一个已有 key
            int idx = rand() % keys_in_index.size();
            auto it = keys_in_index.begin();
            std::advance(it, idx);
            int key = *it;
            bool deleted = ih->delete_entry((const char *)&key, nullptr);
            ASSERT_TRUE(deleted) << "Failed to delete key " << key;
            keys_in_index.erase(it);
        }
    }

    // 验证：索引中的所有 key 都能找到
    for (int key : keys_in_index) {
        std::vector<Rid> result;
        bool found = ih->get_value((const char *)&key, &result, nullptr);
        ASSERT_TRUE(found) << "Key " << key << " should exist but not found";
        ASSERT_EQ(result.size(), 1);
        EXPECT_EQ(result[0].page_no, key);
    }

    // 全表扫描，验证数量和有序性
    Iid begin = ih->leaf_begin();
    Iid end = ih->leaf_end();
    IxScan scan(ih.get(), begin, end, buffer_pool_manager.get());
    int count = 0;
    int prev_key = -1;
    while (!scan.is_end()) {
        Iid cur_iid = scan.iid();
        Rid rid = ih->get_rid(cur_iid);
        EXPECT_GT(rid.page_no, prev_key) << "Scan not in order at position " << count;
        prev_key = rid.page_no;
        count++;
        scan.next();
    }
    EXPECT_EQ(count, (int)keys_in_index.size()) << "Scan count mismatch";
    std::cout << "[IndexTest] Random test passed! " << keys_in_index.size() << " keys in index." << std::endl;

    ix_manager->close_index(ih.get());
    ix_manager->destroy_index(filename, index_cols);
}

/** ==============================================
 *  记录层增强测试
 *  ============================================== */

// 测试1: 模拟SQL链路 — 用已知的结构化数据插入，然后扫描验证
TEST(RecordManagerTest, SQLStyleInsertAndScan) {
    auto disk_manager_ = std::make_unique<DiskManager>();
    auto bpm_ = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager_.get());
    auto rm_ = std::make_unique<RmManager>(disk_manager_.get(), bpm_.get());

    std::string filename = "sql_style_test";
    if (disk_manager_->is_file(filename)) disk_manager_->destroy_file(filename);

    // 模拟 CREATE TABLE t1 (id INT, score FLOAT) → record_size = 8
    int record_size = sizeof(int) + sizeof(float);
    rm_->create_file(filename, record_size);
    auto fh = rm_->open_file(filename);

    EXPECT_EQ(fh->file_hdr_.num_pages, 1);
    EXPECT_EQ(fh->file_hdr_.first_free_page_no, RM_NO_PAGE);

    // 模拟 INSERT
    struct Row { int id; float score; };
    std::vector<Row> rows = {{1, 95.5f}, {2, 88.0f}, {3, 76.5f}};
    std::vector<Rid> rids;
    for (auto &row : rows) {
        char buf[8];
        memcpy(buf, &row.id, sizeof(int));
        memcpy(buf + sizeof(int), &row.score, sizeof(float));
        Rid rid = fh->insert_record(buf, nullptr);
        rids.push_back(rid);
        std::cout << "[SQLStyle] Inserted (id=" << row.id << ") at page=" << rid.page_no
                  << " slot=" << rid.slot_no << std::endl;
    }
    EXPECT_GE(fh->file_hdr_.num_pages, 2);

    // 模拟 SELECT * FROM t1
    int scan_count = 0;
    for (RmScan scan(fh.get()); !scan.is_end(); scan.next()) {
        auto rec = fh->get_record(scan.rid(), nullptr);
        int id; float score;
        memcpy(&id, rec->data, sizeof(int));
        memcpy(&score, rec->data + sizeof(int), sizeof(float));
        std::cout << "[SQLStyle] Scanned (id=" << id << ", score=" << score << ")" << std::endl;
        bool found = false;
        for (auto &row : rows) { if (row.id == id) { EXPECT_FLOAT_EQ(row.score, score); found = true; break; } }
        EXPECT_TRUE(found) << "Scanned id=" << id << " not in original data";
        scan_count++;
    }
    EXPECT_EQ(scan_count, (int)rows.size());
    std::cout << "[SQLStyle] Total scanned: " << scan_count << ". PASS!" << std::endl;

    rm_->close_file(fh.get());
    rm_->destroy_file(filename);
}

// 测试2: 插入直到页面满，验证多页分配和空闲页链表
TEST(RecordManagerTest, PageFullAndMultiPage) {
    auto disk_manager_ = std::make_unique<DiskManager>();
    auto bpm_ = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager_.get());
    auto rm_ = std::make_unique<RmManager>(disk_manager_.get(), bpm_.get());

    std::string filename = "page_full_test";
    if (disk_manager_->is_file(filename)) disk_manager_->destroy_file(filename);

    int record_size = 64;
    rm_->create_file(filename, record_size);
    auto fh = rm_->open_file(filename);
    int rpp = fh->file_hdr_.num_records_per_page;
    std::cout << "[PageFull] records_per_page = " << rpp << std::endl;
    ASSERT_GT(rpp, 0);

    // 插入 2.5 页的记录
    int total = rpp * 2 + rpp / 2;
    std::vector<Rid> rids;
    char buf[64];
    for (int i = 0; i < total; i++) {
        memset(buf, 0, 64);
        memcpy(buf, &i, sizeof(int));
        rids.push_back(fh->insert_record(buf, nullptr));
    }
    EXPECT_GE(fh->file_hdr_.num_pages, 4);

    // 扫描验证
    std::set<int> scanned;
    for (RmScan scan(fh.get()); !scan.is_end(); scan.next()) {
        auto rec = fh->get_record(scan.rid(), nullptr);
        int id; memcpy(&id, rec->data, sizeof(int));
        scanned.insert(id);
    }
    EXPECT_EQ((int)scanned.size(), total);

    // 删除第一页所有记录
    for (int i = 0; i < rpp; i++) fh->delete_record(rids[i], nullptr);
    int after_del = 0;
    for (RmScan scan(fh.get()); !scan.is_end(); scan.next()) after_del++;
    EXPECT_EQ(after_del, total - rpp);

    // 再插入，应该复用空闲页
    int old_pages = fh->file_hdr_.num_pages;
    for (int i = 0; i < rpp / 2; i++) {
        int val = 9000 + i;
        memset(buf, 0, 64);
        memcpy(buf, &val, sizeof(int));
        fh->insert_record(buf, nullptr);
    }
    EXPECT_EQ(fh->file_hdr_.num_pages, old_pages) << "Should reuse freed page";
    std::cout << "[PageFull] Multi-page + free page reuse verified. PASS!" << std::endl;

    rm_->close_file(fh.get());
    rm_->destroy_file(filename);
}

// 测试3: 持久化 — 插入 → close → reopen → 扫描验证
TEST(RecordManagerTest, PersistenceAfterReopen) {
    auto disk_manager_ = std::make_unique<DiskManager>();
    auto bpm_ = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager_.get());
    auto rm_ = std::make_unique<RmManager>(disk_manager_.get(), bpm_.get());

    std::string filename = "persist_test";
    if (disk_manager_->is_file(filename)) disk_manager_->destroy_file(filename);

    int record_size = 32;
    rm_->create_file(filename, record_size);
    auto fh = rm_->open_file(filename);

    int N = 50;
    char buf[32];
    for (int i = 0; i < N; i++) {
        memset(buf, 0, 32);
        memcpy(buf, &i, sizeof(int));
        fh->insert_record(buf, nullptr);
    }
    rm_->close_file(fh.get());
    fh.reset();

    // 重新打开
    fh = rm_->open_file(filename);
    std::set<int> found;
    for (RmScan scan(fh.get()); !scan.is_end(); scan.next()) {
        auto rec = fh->get_record(scan.rid(), nullptr);
        int id; memcpy(&id, rec->data, sizeof(int));
        found.insert(id);
    }
    EXPECT_EQ((int)found.size(), N);
    for (int i = 0; i < N; i++) EXPECT_TRUE(found.count(i)) << "Missing id=" << i;
    std::cout << "[Persistence] " << N << " records survived close/reopen. PASS!" << std::endl;

    rm_->close_file(fh.get());
    rm_->destroy_file(filename);
}

// 测试4: 删除+更新+再插入+扫描
TEST(RecordManagerTest, DeleteUpdateScanIntegration) {
    auto disk_manager_ = std::make_unique<DiskManager>();
    auto bpm_ = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager_.get());
    auto rm_ = std::make_unique<RmManager>(disk_manager_.get(), bpm_.get());

    std::string filename = "del_upd_test";
    if (disk_manager_->is_file(filename)) disk_manager_->destroy_file(filename);

    int rs = (int)sizeof(int);
    rm_->create_file(filename, rs);
    auto fh = rm_->open_file(filename);

    // 插入0..9
    std::vector<Rid> rids;
    for (int i = 0; i < 10; i++) {
        char b[4]; memcpy(b, &i, 4);
        rids.push_back(fh->insert_record(b, nullptr));
    }
    // 删除偶数
    for (int i = 0; i < 10; i += 2) fh->delete_record(rids[i], nullptr);

    std::set<int> remaining;
    for (RmScan scan(fh.get()); !scan.is_end(); scan.next()) {
        auto rec = fh->get_record(scan.rid(), nullptr);
        int v; memcpy(&v, rec->data, 4); remaining.insert(v);
    }
    EXPECT_EQ(remaining.size(), 5u);
    for (int i = 1; i < 10; i += 2) EXPECT_TRUE(remaining.count(i));

    // 更新 1→100, 3→300, 5→500
    for (int i = 1; i < 6; i += 2) {
        int nv = i * 100; char b[4]; memcpy(b, &nv, 4);
        fh->update_record(rids[i], b, nullptr);
    }
    // 再插入3条
    for (int i = 20; i < 23; i++) {
        char b[4]; memcpy(b, &i, 4);
        fh->insert_record(b, nullptr);
    }

    std::set<int> final_vals;
    for (RmScan scan(fh.get()); !scan.is_end(); scan.next()) {
        auto rec = fh->get_record(scan.rid(), nullptr);
        int v; memcpy(&v, rec->data, 4); final_vals.insert(v);
    }
    EXPECT_EQ(final_vals.size(), 8u);
    for (int x : {100, 300, 500, 7, 9, 20, 21, 22}) {
        EXPECT_TRUE(final_vals.count(x)) << "Missing value " << x;
    }
    std::cout << "[DelUpdScan] Delete+Update+Re-insert+Scan verified. PASS!" << std::endl;

    rm_->close_file(fh.get());
    rm_->destroy_file(filename);
}

/** ==============================================
 *  索引层增强测试
 *  ============================================== */

// 大规模插入+删除一致性
TEST(IndexTest, LargeScaleConsistency) {
    auto disk_manager_ = std::make_unique<DiskManager>();
    auto bpm_ = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, disk_manager_.get());
    auto ix_mgr = std::make_unique<IxManager>(disk_manager_.get(), bpm_.get());

    std::string filename = "index_test_large";
    std::vector<ColMeta> index_cols = {{
        .tab_name = filename, .name = "id", .type = TYPE_INT,
        .len = (int)sizeof(int), .offset = 0, .index = false,
    }};

    std::string ix_name = ix_mgr->get_index_name(filename, index_cols);
    if (disk_manager_->is_file(ix_name)) disk_manager_->destroy_file(ix_name);

    ix_mgr->create_index(filename, index_cols);
    auto ih = ix_mgr->open_index(filename, index_cols);

    int N = 1000;
    for (int i = 0; i < N; i++) {
        Rid rid = {.page_no = i, .slot_no = 0};
        ih->insert_entry((const char *)&i, rid, nullptr);
    }
    // 删除偶数
    for (int i = 0; i < N; i += 2) {
        bool ok = ih->delete_entry((const char *)&i, nullptr);
        ASSERT_TRUE(ok) << "Failed to delete " << i;
    }

    // 扫描验证
    Iid begin = ih->leaf_begin();
    Iid end = ih->leaf_end();
    IxScan scan(ih.get(), begin, end, bpm_.get());
    int count = 0, prev = -1;
    while (!scan.is_end()) {
        Rid rid = scan.rid();
        EXPECT_EQ(rid.page_no % 2, 1);
        EXPECT_GT(rid.page_no, prev);
        prev = rid.page_no;
        count++;
        scan.next();
    }
    EXPECT_EQ(count, N / 2);

    // 精确查找
    for (int i = 1; i < N; i += 2) {
        std::vector<Rid> result;
        ASSERT_TRUE(ih->get_value((const char *)&i, &result, nullptr));
    }
    std::cout << "[LargeScale] 1000 insert, 500 delete, scan+search verified. PASS!" << std::endl;

    ix_mgr->close_index(ih.get());
    ix_mgr->destroy_index(filename, index_cols);
}

// ==================== 系统层 + 执行层 综合测试 ====================

class SystemExecTest : public ::testing::Test {
protected:
    std::unique_ptr<DiskManager> dm_;
    std::unique_ptr<BufferPoolManager> bpm_;
    std::unique_ptr<RmManager> rm_mgr_;
    std::unique_ptr<IxManager> ix_mgr_;
    std::unique_ptr<SmManager> sm_mgr_;
    std::unique_ptr<LockManager> lock_mgr_;
    std::unique_ptr<LogManager> log_mgr_;
    Transaction *txn_;
    Context *ctx_;
    std::string db_name_ = "test_sys_exec_db";

    void SetUp() override {
        // 清理旧目录
        std::string cmd = "rm -rf " + db_name_;
        system(cmd.c_str());

        dm_ = std::make_unique<DiskManager>();
        bpm_ = std::make_unique<BufferPoolManager>(BUFFER_POOL_SIZE, dm_.get());
        rm_mgr_ = std::make_unique<RmManager>(dm_.get(), bpm_.get());
        ix_mgr_ = std::make_unique<IxManager>(dm_.get(), bpm_.get());
        sm_mgr_ = std::make_unique<SmManager>(dm_.get(), bpm_.get(), rm_mgr_.get(), ix_mgr_.get());
        lock_mgr_ = std::make_unique<LockManager>();
        log_mgr_ = std::make_unique<LogManager>(dm_.get());

        txn_ = new Transaction(0);
        ctx_ = new Context(lock_mgr_.get(), log_mgr_.get(), txn_);

        sm_mgr_->create_db(db_name_);
        sm_mgr_->open_db(db_name_);
    }

    void TearDown() override {
        sm_mgr_->close_db();
        delete ctx_;
        delete txn_;
        std::string cmd = "rm -rf " + db_name_;
        system(cmd.c_str());
    }

    // 辅助函数：创建 Value
    Value make_int(int v) {
        Value val;
        val.set_int(v);
        return val;
    }
    Value make_float(float v) {
        Value val;
        val.set_float(v);
        return val;
    }
    Value make_string(const std::string &s) {
        Value val;
        val.set_str(s);
        return val;
    }

    // 辅助函数：构造条件
    Condition make_cond(const std::string &tab, const std::string &col, CompOp op, Value val) {
        Condition cond;
        cond.lhs_col = {tab, col};
        cond.op = op;
        cond.is_rhs_val = true;
        cond.rhs_val = val;
        cond.rhs_val.init_raw(val.type == TYPE_STRING ? 20 : 4);
        return cond;
    }

    // 辅助函数：用SeqScan收集所有记录
    int count_records(const std::string &tab_name, std::vector<Condition> conds = {}) {
        auto scan = std::make_unique<SeqScanExecutor>(sm_mgr_.get(), tab_name, conds, ctx_);
        scan->beginTuple();
        int count = 0;
        while (!scan->is_end()) {
            scan->Next();
            count++;
            scan->nextTuple();
        }
        return count;
    }
};

// ========== 系统层测试 ==========

// 测试1：创建表 + 元数据验证
TEST_F(SystemExecTest, CreateTableBasic) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"name", TYPE_STRING, 20},
        {"score", TYPE_FLOAT, 4}
    };
    sm_mgr_->create_table("students", col_defs, ctx_);

    // 验证表存在
    EXPECT_TRUE(sm_mgr_->db_.is_table("students"));
    // 验证文件句柄已注册
    EXPECT_NE(sm_mgr_->fhs_.find("students"), sm_mgr_->fhs_.end());
    // 验证列信息
    auto &tab = sm_mgr_->db_.get_table("students");
    EXPECT_EQ(tab.cols.size(), 3);
    EXPECT_EQ(tab.cols[0].name, "id");
    EXPECT_EQ(tab.cols[0].type, TYPE_INT);
    EXPECT_EQ(tab.cols[1].name, "name");
    EXPECT_EQ(tab.cols[1].type, TYPE_STRING);
    EXPECT_EQ(tab.cols[1].len, 20);
    EXPECT_EQ(tab.cols[2].name, "score");
    EXPECT_EQ(tab.cols[2].type, TYPE_FLOAT);
    // 验证 offset 正确
    EXPECT_EQ(tab.cols[0].offset, 0);
    EXPECT_EQ(tab.cols[1].offset, 4);
    EXPECT_EQ(tab.cols[2].offset, 24);

    std::cout << "[CreateTableBasic] PASS!" << std::endl;
}

// 测试2：重复创建表应抛异常
TEST_F(SystemExecTest, CreateDuplicateTable) {
    std::vector<ColDef> col_defs = {{"id", TYPE_INT, 4}};
    sm_mgr_->create_table("t1", col_defs, ctx_);
    EXPECT_THROW(sm_mgr_->create_table("t1", col_defs, ctx_), TableExistsError);
    std::cout << "[CreateDuplicateTable] PASS!" << std::endl;
}

// 测试3：删除表
TEST_F(SystemExecTest, DropTable) {
    std::vector<ColDef> col_defs = {{"id", TYPE_INT, 4}};
    sm_mgr_->create_table("t1", col_defs, ctx_);
    EXPECT_TRUE(sm_mgr_->db_.is_table("t1"));

    sm_mgr_->drop_table("t1", ctx_);
    EXPECT_FALSE(sm_mgr_->db_.is_table("t1"));
    EXPECT_EQ(sm_mgr_->fhs_.find("t1"), sm_mgr_->fhs_.end());

    // 删除不存在的表应抛异常
    EXPECT_THROW(sm_mgr_->drop_table("t1", ctx_), TableNotFoundError);
    std::cout << "[DropTable] PASS!" << std::endl;
}

// 测试4：创建索引 + 删除索引
TEST_F(SystemExecTest, CreateDropIndex) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"age", TYPE_INT, 4}
    };
    sm_mgr_->create_table("t1", col_defs, ctx_);

    // 创建索引
    sm_mgr_->create_index("t1", {"id"}, ctx_);
    auto &tab = sm_mgr_->db_.get_table("t1");
    EXPECT_TRUE(tab.is_index({"id"}));
    auto ix_name = ix_mgr_->get_index_name("t1", tab.indexes[0].cols);
    EXPECT_NE(sm_mgr_->ihs_.find(ix_name), sm_mgr_->ihs_.end());

    // 重复创建应抛异常
    EXPECT_THROW(sm_mgr_->create_index("t1", {"id"}, ctx_), IndexExistsError);

    // 创建第二个索引
    sm_mgr_->create_index("t1", {"age"}, ctx_);
    EXPECT_TRUE(tab.is_index({"age"}));
    EXPECT_EQ(tab.indexes.size(), 2);

    // 删除第一个索引
    sm_mgr_->drop_index("t1", {"id"}, ctx_);
    EXPECT_FALSE(tab.is_index({"id"}));
    EXPECT_TRUE(tab.is_index({"age"}));
    EXPECT_EQ(tab.indexes.size(), 1);

    // 删除不存在的索引应抛异常
    EXPECT_THROW(sm_mgr_->drop_index("t1", {"id"}, ctx_), IndexNotFoundError);

    std::cout << "[CreateDropIndex] PASS!" << std::endl;
}

// 测试5：drop_table 连带删除索引
TEST_F(SystemExecTest, DropTableWithIndexes) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"age", TYPE_INT, 4}
    };
    sm_mgr_->create_table("t1", col_defs, ctx_);
    sm_mgr_->create_index("t1", {"id"}, ctx_);
    sm_mgr_->create_index("t1", {"age"}, ctx_);

    auto &tab = sm_mgr_->db_.get_table("t1");
    auto ix_name1 = ix_mgr_->get_index_name("t1", tab.indexes[0].cols);
    auto ix_name2 = ix_mgr_->get_index_name("t1", tab.indexes[1].cols);

    sm_mgr_->drop_table("t1", ctx_);

    EXPECT_FALSE(sm_mgr_->db_.is_table("t1"));
    EXPECT_EQ(sm_mgr_->fhs_.find("t1"), sm_mgr_->fhs_.end());
    EXPECT_EQ(sm_mgr_->ihs_.find(ix_name1), sm_mgr_->ihs_.end());
    EXPECT_EQ(sm_mgr_->ihs_.find(ix_name2), sm_mgr_->ihs_.end());

    std::cout << "[DropTableWithIndexes] PASS!" << std::endl;
}

// 测试6：元数据持久化（close + reopen）
TEST_F(SystemExecTest, MetadataPersistence) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"name", TYPE_STRING, 20}
    };
    sm_mgr_->create_table("persist_test", col_defs, ctx_);
    sm_mgr_->create_index("persist_test", {"id"}, ctx_);

    // 关闭数据库
    sm_mgr_->close_db();

    // 重新打开
    sm_mgr_->open_db(db_name_);

    // 验证表和索引都恢复了
    EXPECT_TRUE(sm_mgr_->db_.is_table("persist_test"));
    auto &tab = sm_mgr_->db_.get_table("persist_test");
    EXPECT_EQ(tab.cols.size(), 2);
    EXPECT_EQ(tab.cols[0].name, "id");
    EXPECT_EQ(tab.cols[1].name, "name");
    EXPECT_TRUE(tab.is_index({"id"}));
    EXPECT_NE(sm_mgr_->fhs_.find("persist_test"), sm_mgr_->fhs_.end());
    auto ix_name = ix_mgr_->get_index_name("persist_test", tab.indexes[0].cols);
    EXPECT_NE(sm_mgr_->ihs_.find(ix_name), sm_mgr_->ihs_.end());

    std::cout << "[MetadataPersistence] PASS!" << std::endl;
}

// ========== 执行层测试 ==========

// 测试7：Insert + SeqScan 基础测试
TEST_F(SystemExecTest, InsertAndSeqScan) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"name", TYPE_STRING, 20},
        {"score", TYPE_FLOAT, 4}
    };
    sm_mgr_->create_table("students", col_defs, ctx_);

    // 插入5条记录
    for (int i = 1; i <= 5; i++) {
        std::vector<Value> vals = {make_int(i), make_string("stu_" + std::to_string(i)), make_float(60.0f + i)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "students", vals, ctx_);
        inserter->Next();
    }

    // 全表扫描
    EXPECT_EQ(count_records("students"), 5);

    // 条件扫描：id > 3
    auto cond = make_cond("students", "id", OP_GT, make_int(3));
    EXPECT_EQ(count_records("students", {cond}), 2);

    // 条件扫描：id == 1
    auto cond2 = make_cond("students", "id", OP_EQ, make_int(1));
    EXPECT_EQ(count_records("students", {cond2}), 1);

    std::cout << "[InsertAndSeqScan] PASS!" << std::endl;
}

// 测试8：Delete 测试
TEST_F(SystemExecTest, DeleteRecords) {
    std::vector<ColDef> col_defs = {{"id", TYPE_INT, 4}};
    sm_mgr_->create_table("t1", col_defs, ctx_);

    // 插入10条记录
    for (int i = 0; i < 10; i++) {
        std::vector<Value> vals = {make_int(i)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t1", vals, ctx_);
        inserter->Next();
    }
    EXPECT_EQ(count_records("t1"), 10);

    // 用 SeqScan 找到 id < 5 的记录的 rid
    auto cond = make_cond("t1", "id", OP_LT, make_int(5));
    auto scan = std::make_unique<SeqScanExecutor>(sm_mgr_.get(), "t1", std::vector<Condition>{cond}, ctx_);
    std::vector<Rid> rids_to_delete;
    scan->beginTuple();
    while (!scan->is_end()) {
        rids_to_delete.push_back(scan->rid());
        scan->nextTuple();
    }
    EXPECT_EQ(rids_to_delete.size(), 5);

    // 执行删除
    auto deleter = std::make_unique<DeleteExecutor>(sm_mgr_.get(), "t1", std::vector<Condition>{cond}, rids_to_delete, ctx_);
    deleter->Next();

    // 验证剩余5条
    EXPECT_EQ(count_records("t1"), 5);

    // 验证剩余的都是 id >= 5
    auto cond2 = make_cond("t1", "id", OP_GE, make_int(5));
    EXPECT_EQ(count_records("t1", {cond2}), 5);
    auto cond3 = make_cond("t1", "id", OP_LT, make_int(5));
    EXPECT_EQ(count_records("t1", {cond3}), 0);

    std::cout << "[DeleteRecords] PASS!" << std::endl;
}

// 测试9：Update 测试
TEST_F(SystemExecTest, UpdateRecords) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"val", TYPE_INT, 4}
    };
    sm_mgr_->create_table("t1", col_defs, ctx_);

    // 插入5条：(0,0), (1,1), (2,2), (3,3), (4,4)
    for (int i = 0; i < 5; i++) {
        std::vector<Value> vals = {make_int(i), make_int(i)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t1", vals, ctx_);
        inserter->Next();
    }

    // 找到 id >= 3 的记录
    auto cond = make_cond("t1", "id", OP_GE, make_int(3));
    auto scan = std::make_unique<SeqScanExecutor>(sm_mgr_.get(), "t1", std::vector<Condition>{cond}, ctx_);
    std::vector<Rid> rids;
    scan->beginTuple();
    while (!scan->is_end()) {
        rids.push_back(scan->rid());
        scan->nextTuple();
    }
    EXPECT_EQ(rids.size(), 2);

    // UPDATE t1 SET val = 999 WHERE id >= 3
    Value new_val = make_int(999);
    new_val.init_raw(4);
    SetClause clause;
    clause.lhs = {"t1", "val"};
    clause.rhs = new_val;
    auto updater = std::make_unique<UpdateExecutor>(sm_mgr_.get(), "t1", std::vector<SetClause>{clause},
                                                     std::vector<Condition>{cond}, rids, ctx_);
    updater->Next();

    // 验证：val == 999 的记录应该有2条
    auto cond2 = make_cond("t1", "val", OP_EQ, make_int(999));
    EXPECT_EQ(count_records("t1", {cond2}), 2);

    // 验证：总记录数不变
    EXPECT_EQ(count_records("t1"), 5);

    std::cout << "[UpdateRecords] PASS!" << std::endl;
}

// 测试10：Insert + Index 联动测试
TEST_F(SystemExecTest, InsertWithIndex) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"val", TYPE_INT, 4}
    };
    sm_mgr_->create_table("t1", col_defs, ctx_);
    sm_mgr_->create_index("t1", {"id"}, ctx_);

    auto &tab = sm_mgr_->db_.get_table("t1");
    auto ix_name = ix_mgr_->get_index_name("t1", tab.indexes[0].cols);

    // 插入100条记录
    for (int i = 0; i < 100; i++) {
        std::vector<Value> vals = {make_int(i), make_int(i * 10)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t1", vals, ctx_);
        inserter->Next();
    }

    EXPECT_EQ(count_records("t1"), 100);

    // 验证索引中能找到每一个key
    auto ih = sm_mgr_->ihs_.at(ix_name).get();
    for (int i = 0; i < 100; i++) {
        std::vector<Rid> result;
        ASSERT_TRUE(ih->get_value((const char *)&i, &result, nullptr));
        EXPECT_EQ(result.size(), 1);
    }

    std::cout << "[InsertWithIndex] PASS!" << std::endl;
}

// 测试11：Delete + Index 联动测试
TEST_F(SystemExecTest, DeleteWithIndex) {
    std::vector<ColDef> col_defs = {{"id", TYPE_INT, 4}};
    sm_mgr_->create_table("t1", col_defs, ctx_);
    sm_mgr_->create_index("t1", {"id"}, ctx_);

    auto &tab = sm_mgr_->db_.get_table("t1");
    auto ix_name = ix_mgr_->get_index_name("t1", tab.indexes[0].cols);

    // 插入50条
    for (int i = 0; i < 50; i++) {
        std::vector<Value> vals = {make_int(i)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t1", vals, ctx_);
        inserter->Next();
    }

    // 删除偶数 id
    auto cond = make_cond("t1", "id", OP_LT, make_int(25));
    auto scan = std::make_unique<SeqScanExecutor>(sm_mgr_.get(), "t1", std::vector<Condition>{cond}, ctx_);
    std::vector<Rid> rids;
    scan->beginTuple();
    while (!scan->is_end()) {
        rids.push_back(scan->rid());
        scan->nextTuple();
    }
    auto deleter = std::make_unique<DeleteExecutor>(sm_mgr_.get(), "t1", std::vector<Condition>{cond}, rids, ctx_);
    deleter->Next();

    EXPECT_EQ(count_records("t1"), 25);

    // 验证索引一致性：0~24不在索引中，25~49在索引中
    auto ih = sm_mgr_->ihs_.at(ix_name).get();
    for (int i = 0; i < 25; i++) {
        std::vector<Rid> result;
        EXPECT_FALSE(ih->get_value((const char *)&i, &result, nullptr));
    }
    for (int i = 25; i < 50; i++) {
        std::vector<Rid> result;
        EXPECT_TRUE(ih->get_value((const char *)&i, &result, nullptr));
    }

    std::cout << "[DeleteWithIndex] PASS!" << std::endl;
}

// 测试12：Update + Index 联动测试
TEST_F(SystemExecTest, UpdateWithIndex) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"val", TYPE_INT, 4}
    };
    sm_mgr_->create_table("t1", col_defs, ctx_);
    sm_mgr_->create_index("t1", {"id"}, ctx_);

    auto &tab = sm_mgr_->db_.get_table("t1");
    auto ix_name = ix_mgr_->get_index_name("t1", tab.indexes[0].cols);

    // 插入10条：(0,0)...(9,9)
    for (int i = 0; i < 10; i++) {
        std::vector<Value> vals = {make_int(i), make_int(i)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t1", vals, ctx_);
        inserter->Next();
    }

    // UPDATE t1 SET id = id + 100 WHERE id < 5
    auto cond = make_cond("t1", "id", OP_LT, make_int(5));
    auto scan = std::make_unique<SeqScanExecutor>(sm_mgr_.get(), "t1", std::vector<Condition>{cond}, ctx_);
    std::vector<Rid> rids;
    scan->beginTuple();
    while (!scan->is_end()) {
        rids.push_back(scan->rid());
        scan->nextTuple();
    }

    // 逐条更新 id = old_id + 100
    auto fh = sm_mgr_->fhs_.at("t1").get();
    for (auto &rid : rids) {
        auto rec = fh->get_record(rid, ctx_);
        int old_id = *(int *)(rec->data);
        int new_id = old_id + 100;
        Value new_val = make_int(new_id);
        new_val.init_raw(4);
        SetClause clause;
        clause.lhs = {"t1", "id"};
        clause.rhs = new_val;
        auto updater = std::make_unique<UpdateExecutor>(sm_mgr_.get(), "t1", std::vector<SetClause>{clause},
                                                         std::vector<Condition>{}, std::vector<Rid>{rid}, ctx_);
        updater->Next();
    }

    // 验证索引：旧key 0~4不在，新key 100~104在，5~9也在
    auto ih = sm_mgr_->ihs_.at(ix_name).get();
    for (int i = 0; i < 5; i++) {
        std::vector<Rid> result;
        EXPECT_FALSE(ih->get_value((const char *)&i, &result, nullptr));
    }
    for (int i = 5; i < 10; i++) {
        std::vector<Rid> result;
        EXPECT_TRUE(ih->get_value((const char *)&i, &result, nullptr));
    }
    for (int i = 100; i < 105; i++) {
        std::vector<Rid> result;
        EXPECT_TRUE(ih->get_value((const char *)&i, &result, nullptr));
    }

    EXPECT_EQ(count_records("t1"), 10);
    std::cout << "[UpdateWithIndex] PASS!" << std::endl;
}

// 测试13：大批量 Insert + Delete + 验证一致性
TEST_F(SystemExecTest, LargeScaleInsertDelete) {
    std::vector<ColDef> col_defs = {{"id", TYPE_INT, 4}};
    sm_mgr_->create_table("big", col_defs, ctx_);
    sm_mgr_->create_index("big", {"id"}, ctx_);

    auto &tab = sm_mgr_->db_.get_table("big");
    auto ix_name = ix_mgr_->get_index_name("big", tab.indexes[0].cols);
    int N = 500;

    // 插入 N 条
    for (int i = 0; i < N; i++) {
        std::vector<Value> vals = {make_int(i)};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "big", vals, ctx_);
        inserter->Next();
    }
    EXPECT_EQ(count_records("big"), N);

    // 删除所有偶数
    auto cond_even = make_cond("big", "id", OP_LT, make_int(N));
    auto scan = std::make_unique<SeqScanExecutor>(sm_mgr_.get(), "big", std::vector<Condition>{}, ctx_);
    std::vector<Rid> even_rids;
    scan->beginTuple();
    while (!scan->is_end()) {
        auto rec = scan->Next();
        int id = *(int *)(rec->data);
        if (id % 2 == 0) {
            even_rids.push_back(scan->rid());
        }
        scan->nextTuple();
    }
    auto deleter = std::make_unique<DeleteExecutor>(sm_mgr_.get(), "big", std::vector<Condition>{}, even_rids, ctx_);
    deleter->Next();

    EXPECT_EQ(count_records("big"), N / 2);

    // 验证索引一致性
    auto ih = sm_mgr_->ihs_.at(ix_name).get();
    for (int i = 0; i < N; i++) {
        std::vector<Rid> result;
        if (i % 2 == 0) {
            EXPECT_FALSE(ih->get_value((const char *)&i, &result, nullptr));
        } else {
            EXPECT_TRUE(ih->get_value((const char *)&i, &result, nullptr));
        }
    }

    std::cout << "[LargeScaleInsertDelete] N=" << N << " PASS!" << std::endl;
}

// 测试14：多表操作
TEST_F(SystemExecTest, MultipleTablesOps) {
    // 创建3张表
    sm_mgr_->create_table("t1", {{"a", TYPE_INT, 4}}, ctx_);
    sm_mgr_->create_table("t2", {{"b", TYPE_INT, 4}, {"c", TYPE_STRING, 20}}, ctx_);
    sm_mgr_->create_table("t3", {{"x", TYPE_FLOAT, 4}}, ctx_);

    EXPECT_TRUE(sm_mgr_->db_.is_table("t1"));
    EXPECT_TRUE(sm_mgr_->db_.is_table("t2"));
    EXPECT_TRUE(sm_mgr_->db_.is_table("t3"));

    // 分别插入数据
    for (int i = 0; i < 10; i++) {
        auto ins1 = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t1", std::vector<Value>{make_int(i)}, ctx_);
        ins1->Next();
        auto ins2 = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t2", std::vector<Value>{make_int(i), make_string("row_" + std::to_string(i))}, ctx_);
        ins2->Next();
        auto ins3 = std::make_unique<InsertExecutor>(sm_mgr_.get(), "t3", std::vector<Value>{make_float(i * 1.5f)}, ctx_);
        ins3->Next();
    }

    EXPECT_EQ(count_records("t1"), 10);
    EXPECT_EQ(count_records("t2"), 10);
    EXPECT_EQ(count_records("t3"), 10);

    // 删除 t1
    sm_mgr_->drop_table("t1", ctx_);
    EXPECT_FALSE(sm_mgr_->db_.is_table("t1"));
    EXPECT_TRUE(sm_mgr_->db_.is_table("t2"));
    EXPECT_TRUE(sm_mgr_->db_.is_table("t3"));

    // t2 和 t3 数据不受影响
    EXPECT_EQ(count_records("t2"), 10);
    EXPECT_EQ(count_records("t3"), 10);

    std::cout << "[MultipleTablesOps] PASS!" << std::endl;
}

// 测试15：持久化后数据完整性（写入数据 → close → reopen → 验证数据还在）
TEST_F(SystemExecTest, DataPersistenceAfterReopen) {
    std::vector<ColDef> col_defs = {
        {"id", TYPE_INT, 4},
        {"name", TYPE_STRING, 20}
    };
    sm_mgr_->create_table("persist", col_defs, ctx_);

    // 插入20条
    for (int i = 0; i < 20; i++) {
        std::vector<Value> vals = {make_int(i), make_string("name_" + std::to_string(i))};
        auto inserter = std::make_unique<InsertExecutor>(sm_mgr_.get(), "persist", vals, ctx_);
        inserter->Next();
    }
    EXPECT_EQ(count_records("persist"), 20);

    // 关闭并重新打开
    sm_mgr_->close_db();
    sm_mgr_->open_db(db_name_);

    // 数据还在
    EXPECT_EQ(count_records("persist"), 20);

    // 条件查询也正确
    auto cond = make_cond("persist", "id", OP_GE, make_int(15));
    EXPECT_EQ(count_records("persist", {cond}), 5);

    std::cout << "[DataPersistenceAfterReopen] PASS!" << std::endl;
}
