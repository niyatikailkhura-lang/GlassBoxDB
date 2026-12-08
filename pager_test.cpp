#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

constexpr std::size_t PAGE_SIZE = 4096; // Fixed 4 KiB block
using PageId = std::uint32_t;
using PageData = std::array<char, PAGE_SIZE>;

class DiskManager {
public:
    explicit DiskManager(const std::string& filename) : filename_(filename) {
        // Open existing binary file for read/write
        file_.open(filename_, std::ios::binary | std::ios::in | std::ios::out);
        if (!file_.is_open()) {
            // File doesn't exist yet: create it, then reopen in read/write mode
            std::ofstream create(filename_, std::ios::binary);
            create.close();
            file_.open(filename_, std::ios::binary | std::ios::in | std::ios::out);
        }
        if (!file_.is_open()) {
            throw std::runtime_error("Failed to open database file: " + filename_);
        }
    }

    ~DiskManager() {
        if (file_.is_open()) {
            file_.close();
        }
    }

    // Read one exact 4096-byte page from disk into RAM
    void ReadPage(PageId page_id, PageData& out_buffer) {
        std::streamoff offset = static_cast<std::streamoff>(page_id) * PAGE_SIZE;
        file_.clear(); // Clear any prior EOF flags before seeking
        file_.seekg(offset, std::ios::beg);
        file_.read(out_buffer.data(), PAGE_SIZE);

        // If reading past current file size (uninitialized page), zero-fill the rest
        std::streamsize bytes_read = file_.gcount();
        if (bytes_read < static_cast<std::streamsize>(PAGE_SIZE)) {
            std::memset(out_buffer.data() + bytes_read, 0, PAGE_SIZE - bytes_read);
            file_.clear();
        }
    }

    // Write one exact 4096-byte page from RAM onto disk
    void WritePage(PageId page_id, const PageData& buffer) {
        std::streamoff offset = static_cast<std::streamoff>(page_id) * PAGE_SIZE;
        file_.clear();
        file_.seekp(offset, std::ios::beg);
        file_.write(buffer.data(), PAGE_SIZE);
        file_.flush(); // Force OS buffer flush so data actually hits disk
    }

    // Allocate a new page ID at the end of the file
    PageId AllocatePage() {
        file_.clear();
        file_.seekg(0, std::ios::end);
        std::streamoff file_size = file_.tellg();
        PageId new_id = static_cast<PageId>(file_size / PAGE_SIZE);

        PageData empty_page{};
        WritePage(new_id, empty_page);
        return new_id;
    }

private:
    std::string filename_;
    std::fstream file_;
};

int main() {
    DiskManager disk("test_data.db");

    // 1. Allocate Page 0 and Page 1 (file becomes 8,192 bytes)
    PageId p0 = disk.AllocatePage();
    PageId p1 = disk.AllocatePage();

    // 2. Put text into Page 1's 4096-byte array and write it to disk
    PageData write_buf{};
    std::string msg = "Page 1 Header: GlassBox DB Pager Works!";
    std::memcpy(write_buf.data(), msg.c_str(), msg.size() + 1);
    disk.WritePage(p1, write_buf);

    // 3. Read Page 1 back into a fresh RAM array to verify persistence
    PageData read_buf{};
    disk.ReadPage(p1, read_buf);

    std::cout << "Allocated IDs: " << p0 << ", " << p1 << "\n";
    std::cout << "Read from Page 1: " << read_buf.data() << "\n";
    return 0;
}