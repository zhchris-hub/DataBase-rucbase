/* Copyright (c) 2023 Renmin University of China
RMDB is licensed under Mulan PSL v2.
You can use this software according to the terms and conditions of the Mulan PSL v2.
You may obtain a copy of Mulan PSL v2 at:
        http://license.coscl.org.cn/MulanPSL2
THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
See the Mulan PSL v2 for more details. */

#include "storage/disk_manager.h"

#include <assert.h>    // for assert
#include <string.h>    // for memset
#include <sys/stat.h>  // for stat
#include <unistd.h>    // for lseek
#include <string>
#include <filesystem>
#include <cerrno>
#include <limits>
#include <errors.h>
#include "defs.h"

DiskManager::DiskManager() { memset(fd2pageno_, 0, MAX_FD * (sizeof(std::atomic<page_id_t>) / sizeof(char))); }

/**
 * @description: 将数据写入文件的指定磁盘页面中
 * @param {int} fd 磁盘文件的文件句柄
 * @param {page_id_t} page_no 写入目标页面的page_id
 * @param {char} *offset 要写入磁盘的数据
 * @param {int} num_bytes 要写入磁盘的数据大小
 */
void DiskManager::write_page(int fd, page_id_t page_no, const char *data, int num_bytes) {
    if (page_no < 0 || num_bytes < 0 || num_bytes > PAGE_SIZE) throw InternalError("Invalid page write");
    if (before_page_write_) before_page_write_();
    const off_t base = static_cast<off_t>(page_no) * PAGE_SIZE;
    int written = 0;
    while (written < num_bytes) {
        const ssize_t n = pwrite(fd, data + written, num_bytes - written, base + written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw UnixError();
        written += static_cast<int>(n);
    }
}

/**
 * @description: 读取文件中指定编号的页面中的部分数据到内存中
 * @param {int} fd 磁盘文件的文件句柄
 * @param {page_id_t} page_no 指定的页面编号
 * @param {char} *offset 读取的内容写入到offset中
 * @param {int} num_bytes 读取的数据量大小
 */
void DiskManager::read_page(int fd, page_id_t page_no, char *data, int num_bytes) {
    if (page_no < 0 || num_bytes < 0 || num_bytes > PAGE_SIZE) throw InternalError("Invalid page read");
    const off_t base = static_cast<off_t>(page_no) * PAGE_SIZE;
    int received = 0;
    while (received < num_bytes) {
        const ssize_t n = pread(fd, data + received, num_bytes - received, base + received);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw UnixError();
        if (n == 0) throw InternalError("DiskManager::read_page reached file end");
        received += static_cast<int>(n);
    }
}

/**
 * @description: 分配一个新的页号
 * @return {page_id_t} 分配的新页号
 * @param {int} fd 指定文件的文件句柄
 */
page_id_t DiskManager::allocate_page(int fd) {
    // 简单的自增分配策略，指定文件的页面编号加1
    assert(fd >= 0 && fd < MAX_FD);
    return fd2pageno_[fd]++;
}

void DiskManager::deallocate_page(__attribute__((unused)) page_id_t page_id) {}

bool DiskManager::is_dir(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void DiskManager::create_dir(const std::string &path) {
    if (!std::filesystem::create_directory(path)) throw FileExistsError(path);
}

void DiskManager::destroy_dir(const std::string &path) {
    std::filesystem::remove_all(path);
}

/**
 * @description: 判断指定路径文件是否存在
 * @return {bool} 若指定路径文件存在则返回true 
 * @param {string} &path 指定路径文件
 */
bool DiskManager::is_file(const std::string &path) {
    // 用struct stat获取文件信息
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

/**
 * @description: 用于创建指定路径文件
 * @return {*}
 * @param {string} &path
 */
void DiskManager::create_file(const std::string &path) {
    std::lock_guard<std::recursive_mutex> guard(files_latch_);
    // Todo:
    // 调用open()函数，使用O_CREAT模式
    // 注意不能重复创建相同文件
    if (is_file(path))
    {
        throw FileExistsError(path);
    }
    //.c_str()函数将C++ string模式字符串转化为 C 语言字符串形式
    int fd = open (path.c_str(), O_CREAT | O_RDWR, 0600);
    if (fd < 0)
    {
        throw UnixError();
    }
    close(fd);
} 

/**
 * @description: 删除指定路径的文件
 * @param {string} &path 文件所在路径
 */
void DiskManager::destroy_file(const std::string &path) {
    std::lock_guard<std::recursive_mutex> guard(files_latch_);
    // Todo:
    // 调用unlink()函数
    // 注意不能删除未关闭的文件
    if (path2fd_.count(path))
    {
        throw FileNotClosedError(path);
    }
    if (unlink(path.c_str()) < 0)
    {
        throw FileNotFoundError(path);
    }
}


/**
 * @description: 打开指定路径文件 
 * @return {int} 返回打开的文件的文件句柄
 * @param {string} &path 文件所在路径
 */
int DiskManager::open_file(const std::string &path) {
    std::lock_guard<std::recursive_mutex> guard(files_latch_);
    // Todo:
    // 调用open()函数，使用O_RDWR模式
    // 注意不能重复打开相同文件，并且需要更新文件打开列表
    if (path2fd_.count(path))
    {
        throw FileNotClosedError(path);
    }
    int fd = open (path.c_str(), O_RDWR, 0600);
    if (fd < 0)
    {
        throw FileNotFoundError(path);
    }
    if (fd >= MAX_FD) { close(fd); throw InternalError("Too many open files"); }
    path2fd_[path] = fd;
    fd2path_[fd] = path;
    fd2pageno_[fd] = (get_file_size(path) + PAGE_SIZE - 1) / PAGE_SIZE;
    return fd;
}

/**
 * @description:用于关闭指定路径文件 
 * @param {int} fd 打开的文件的文件句柄
 */
void DiskManager::close_file(int fd) {
    std::lock_guard<std::recursive_mutex> guard(files_latch_);
    // Todo:
    // 调用close()函数
    // 注意不能关闭未打开的文件，并且需要更新文件打开列表
    if (!fd2path_.count(fd))
    {
        throw FileNotOpenError(fd);
    }
    std::string path = fd2path_[fd];
    if(close(fd) == -1)
    {
        throw UnixError();
    }
    fd2path_.erase(fd);
    path2fd_.erase(path);
}


/**
 * @description: 获得文件的大小
 * @return {int} 文件的大小
 * @param {string} &file_name 文件名
 */
int DiskManager::get_file_size(const std::string &file_name) {
    struct stat stat_buf;
    int rc = stat(file_name.c_str(), &stat_buf);
    if (rc != 0) return -1;
    if (stat_buf.st_size > std::numeric_limits<int>::max())
        throw InternalError("File exceeds supported size");
    return static_cast<int>(stat_buf.st_size);
}

/**
 * @description: 根据文件句柄获得文件名
 * @return {string} 文件句柄对应文件的文件名
 * @param {int} fd 文件句柄
 */
std::string DiskManager::get_file_name(int fd) {
    std::lock_guard<std::recursive_mutex> guard(files_latch_);
    if (!fd2path_.count(fd)) {
        throw FileNotOpenError(fd);
    }
    return fd2path_[fd];
}

/**
 * @description:  获得文件名对应的文件句柄
 * @return {int} 文件句柄
 * @param {string} &file_name 文件名
 */
int DiskManager::get_file_fd(const std::string &file_name) {
    std::lock_guard<std::recursive_mutex> guard(files_latch_);
    if (!path2fd_.count(file_name)) {
        return open_file(file_name);
    }
    return path2fd_[file_name];
}


/**
 * @description:  读取日志文件内容
 * @return {int} 返回读取的数据量，若为-1说明读取数据的起始位置超过了文件大小
 * @param {char} *log_data 读取内容到log_data中
 * @param {int} size 读取的数据量大小
 * @param {int} offset 读取的内容在文件中的位置
 */
void DiskManager::open_log_locked() {
    if (log_fd_ >= 0) return;
    log_fd_ = open(LOG_FILE_NAME.c_str(), O_RDWR | O_CREAT, 0600);
    if (log_fd_ < 0) throw UnixError();
}

int DiskManager::read_log(char *data, int size, int offset) {
    if (size < 0 || offset < 0) throw InternalError("Invalid WAL read");
    std::lock_guard<std::mutex> guard(log_latch_);
    open_log_locked();
    int received = 0;
    while (received < size) {
        ssize_t n = pread(log_fd_, data + received, size - received, static_cast<off_t>(offset) + received);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw UnixError();
        if (n == 0) break;
        received += static_cast<int>(n);
    }
    return received;
}

void DiskManager::write_log(char *data, int size) {
    if (size < 0) throw InternalError("Invalid WAL write");
    std::lock_guard<std::mutex> guard(log_latch_);
    open_log_locked();
    const off_t base = lseek(log_fd_, 0, SEEK_END);
    if (base < 0) throw UnixError();
    int written = 0;
    while (written < size) {
        ssize_t n = pwrite(log_fd_, data + written, size - written, base + written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw UnixError();
        written += static_cast<int>(n);
    }
}

void DiskManager::sync_file(int fd) {
    while (fsync(fd) != 0) {
        if (errno != EINTR) throw UnixError();
    }
}

void DiskManager::sync_log() {
    std::lock_guard<std::mutex> guard(log_latch_);
    if (log_fd_ >= 0) sync_file(log_fd_);
}

void DiskManager::truncate_log(int size) {
    if (size < 0) throw InternalError("Invalid WAL truncation");
    std::lock_guard<std::mutex> guard(log_latch_);
    open_log_locked();
    if (ftruncate(log_fd_, size) != 0) throw UnixError();
    sync_file(log_fd_);
}

void DiskManager::close_log() {
    std::lock_guard<std::mutex> guard(log_latch_);
    if (log_fd_ >= 0) {
        close(log_fd_);
        log_fd_ = -1;
    }
}

DiskManager::~DiskManager() {
    close_log();
    for (const auto &entry : fd2path_) close(entry.first);
}
