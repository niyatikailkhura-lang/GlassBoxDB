#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::size_t POOL_SIZE = 4;
constexpr std::size_t MAX_KEYS = 3;
using PageId = std::uint32_t;
constexpr PageId INVALID_PAGE_ID = 0xFFFFFFFF;
using PageData = std::array<char, PAGE_SIZE>;

// --- Layer 1: DiskManager ---
class DiskManager {
public:
    explicit DiskManager(const std::string& filename) : filename_(filename) {
        file_.open(filename_, std::ios::binary | std::ios::in | std::ios::out);
        if (!file_.is_open()) {
            std::ofstream create(filename_, std::ios::binary);
            create.close();
            file_.open(filename_, std::ios::binary | std::ios::in | std::ios::out);
        }
        if (!file_.is_open()) throw std::runtime_error("Cannot open " + filename_);
    }

    PageId AllocatePage() {
        file_.clear();
        file_.seekg(0, std::ios::end);
        PageId new_id = static_cast<PageId>(file_.tellg() / PAGE_SIZE);
        PageData empty{};
        WritePage(new_id, empty);
        return new_id;
    }

    void ReadPage(PageId page_id, PageData& out) {
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(page_id) * PAGE_SIZE, std::ios::beg);
        file_.read(out.data(), PAGE_SIZE);
        std::streamsize n = file_.gcount();
        if (n < static_cast<std::streamsize>(PAGE_SIZE)) {
            std::memset(out.data() + n, 0, PAGE_SIZE - n);
            file_.clear();
        }
    }

    void WritePage(PageId page_id, const PageData& buf) {
        file_.clear();
        file_.seekp(static_cast<std::streamoff>(page_id) * PAGE_SIZE, std::ios::beg);
        file_.write(buf.data(), PAGE_SIZE);
        file_.flush();
    }

private:
    std::string filename_;
    std::fstream file_;
};

// --- Layer 3: BufferPoolManager (with Crash Simulation) ---
struct Frame {
    PageId page_id = INVALID_PAGE_ID;
    PageData data{};
    int pin_count = 0;
    bool is_dirty = false;
    uint64_t last_used = 0;
};

class BufferPoolManager {
public:
    explicit BufferPoolManager(DiskManager& disk) : disk_(disk) {}

    PageData* NewPage(PageId& out_id) {
        out_id = disk_.AllocatePage();
        return FetchPage(out_id);
    }

    PageData* FetchPage(PageId page_id) {
        ++clock_;
        auto it = page_table_.find(page_id);
        if (it != page_table_.end()) {
            Frame& f = frames_[it->second];
            ++f.pin_count;
            f.last_used = clock_;
            return &f.data;
        }
        size_t victim_idx = FindVictimFrame();
        Frame& victim = frames_[victim_idx];
        if (victim.page_id != INVALID_PAGE_ID) {
            if (victim.is_dirty) disk_.WritePage(victim.page_id, victim.data);
            page_table_.erase(victim.page_id);
        }
        disk_.ReadPage(page_id, victim.data);
        victim.page_id = page_id;
        victim.pin_count = 1;
        victim.is_dirty = false;
        victim.last_used = clock_;
        page_table_[page_id] = victim_idx;
        return &victim.data;
    }

    void UnpinPage(PageId page_id, bool is_dirty) {
        auto it = page_table_.find(page_id);
        if (it == page_table_.end()) return;
        Frame& f = frames_[it->second];
        if (f.pin_count > 0) --f.pin_count;
        if (is_dirty) f.is_dirty = true;
    }

    void FlushAll() {
        for (auto& f : frames_) {
            if (f.page_id != INVALID_PAGE_ID && f.is_dirty) {
                disk_.WritePage(f.page_id, f.data);
                f.is_dirty = false;
            }
        }
    }

    // "Pull the plug": wipes RAM immediately WITHOUT flushing dirty pages to disk!
    void SimulatePowerCut() {
        for (auto& f : frames_) {
            f = Frame{};
        }
        page_table_.clear();
        clock_ = 0;
        std::cout << "[CRASH] Power cut! All 4 RAM frames wiped (unflushed dirty data lost).\n";
    }

private:
    size_t FindVictimFrame() {
        for (size_t i = 0; i < POOL_SIZE; ++i)
            if (frames_[i].page_id == INVALID_PAGE_ID) return i;
        size_t best = POOL_SIZE;
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (size_t i = 0; i < POOL_SIZE; ++i) {
            if (frames_[i].pin_count == 0 && frames_[i].last_used < oldest) {
                oldest = frames_[i].last_used;
                best = i;
            }
        }
        if (best == POOL_SIZE) throw std::runtime_error("All frames pinned!");
        return best;
    }

    DiskManager& disk_;
    std::array<Frame, POOL_SIZE> frames_{};
    std::unordered_map<PageId, size_t> page_table_;
    uint64_t clock_ = 0;
};

// --- Layer 2: LeafPage ---
struct LeafEntry {
    int32_t key;
    char value[32];
};

struct alignas(8) LeafPage {
    uint8_t is_leaf = 1;
    uint16_t num_keys = 0;
    uint32_t next_leaf = INVALID_PAGE_ID;
    LeafEntry entries[MAX_KEYS];
};

// --- Layer 5: Write-Ahead Log (WAL) ---
class WriteAheadLog {
public:
    explicit WriteAheadLog(const std::string& filename) : filename_(filename) {
        log_out_.open(filename_, std::ios::app);
        if (!log_out_.is_open()) throw std::runtime_error("Cannot open WAL: " + filename_);
    }

    // Step 1 of every write: append receipt to disk BEFORE touching RAM
    uint64_t AppendPut(int32_t key, const std::string& val) {
        ++lsn_;
        log_out_ << lsn_ << " PUT " << key << " " << val << "\n";
        log_out_.flush(); // Force receipt onto disk immediately
        std::cout << "[WAL  ] Flushed LSN " << lsn_ << ": PUT " << key << " " << val << "\n";
        return lsn_;
    }

    uint64_t CurrentLSN() const { return lsn_; }

    // Read all logged commands from disk for crash recovery
    void Replay(auto apply_fn) {
        std::ifstream in(filename_);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            std::istringstream iss(line);
            uint64_t record_lsn;
            std::string op, val;
            int32_t key;
            if (iss >> record_lsn >> op >> key >> val && op == "PUT") {
                lsn_ = record_lsn;
                apply_fn(record_lsn, key, val);
            }
        }
    }

private:
    std::string filename_;
    std::ofstream log_out_;
    uint64_t lsn_ = 0;
};

// --- Putting All 5 Layers Together ---
class MiniGlassBoxEngine {
public:
    MiniGlassBoxEngine(const std::string& db_file, const std::string& wal_file)
        : disk_(db_file), bpm_(disk_), wal_(wal_file) {
        // Initialize Page 0 on disk if brand new
        PageId p0;
        PageData* raw = bpm_.NewPage(p0);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());
        *leaf = LeafPage{};
        bpm_.UnpinPage(0, true);
        bpm_.FlushAll(); // Page 0 header safely on disk
    }

    void Put(int32_t key, const std::string& val) {
        // 1. Write-Ahead Log FIRST (durability guarantee)
        wal_.AppendPut(key, val);

        // 2. Mutate Page 0 in RAM Buffer Pool (leaves page DIRTY in RAM)
        ApplyToPage(key, val);
    }

    std::optional<std::string> Get(int32_t key) {
        PageData* raw = bpm_.FetchPage(0);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());
        std::optional<std::string> found = std::nullopt;
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                found = std::string(leaf->entries[i].value);
                break;
            }
        }
        bpm_.UnpinPage(0, false);
        return found;
    }

    void PullThePlug() {
        bpm_.SimulatePowerCut();
    }

    void Recover() {
        std::cout << "[RECOV] Scanning WAL to replay lost RAM mutations...\n";
        wal_.Replay([this](uint64_t lsn, int32_t key, const std::string& val) {
            std::cout << "[REDO ] Replaying LSN " << lsn << ": PUT " << key << " " << val << "\n";
            ApplyToPage(key, val);
        });
        bpm_.FlushAll(); // Save recovered state cleanly to disk
        std::cout << "[RECOV] Recovery complete! WAL frontier at LSN " << wal_.CurrentLSN() << ".\n";
    }

private:
    void ApplyToPage(int32_t key, const std::string& val) {
        PageData* raw = bpm_.FetchPage(0);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());

        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                std::memset(leaf->entries[i].value, 0, 32);
                std::strncpy(leaf->entries[i].value, val.c_str(), 31);
                bpm_.UnpinPage(0, true);
                return;
            }
        }
        if (leaf->num_keys < MAX_KEYS) {
            int pos = leaf->num_keys;
            while (pos > 0 && leaf->entries[pos - 1].key > key) {
                leaf->entries[pos] = leaf->entries[pos - 1];
                --pos;
            }
            leaf->entries[pos].key = key;
            std::memset(leaf->entries[pos].value, 0, 32);
            std::strncpy(leaf->entries[pos].value, val.c_str(), 31);
            ++leaf->num_keys;
        }
        // Notice: is_dirty=true, so edit stays in RAM until eviction or FlushAll()!
        bpm_.UnpinPage(0, true);
    }

    DiskManager disk_;
    BufferPoolManager bpm_;
    WriteAheadLog wal_;
};

int main() {
    // Clean old test files so LSN starts at 1
    std::remove("wal_data.db");
    std::remove("wal_test.log");

    MiniGlassBoxEngine db("wal_data.db", "wal_test.log");

    // 1. Insert 2 items -> logged to WAL, sitting DIRTY in RAM (NOT yet in wal_data.db!)
    db.Put(10, "Laptop");
    db.Put(42, "Keyboard");
    std::cout << "Before crash -> GET 42: " << db.Get(42).value_or("MISSING") << "\n\n";

    // 2. Simulate sudden power outage (wipes RAM!)
    db.PullThePlug();
    std::cout << "Right after crash (before recovery) -> GET 42: "
              << db.Get(42).value_or("MISSING (lost from RAM!)") << "\n\n";

    // 3. Run crash recovery from WAL -> restores 10 and 42!
    db.Recover();
    std::cout << "After recovery -> GET 42: " << db.Get(42).value_or("MISSING") << "\n";
    return 0;
}