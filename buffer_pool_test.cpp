#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::size_t POOL_SIZE = 4; // Matches the 4 Frames in GlassBox DB UI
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

    void ReadPage(PageId page_id, PageData& out) {
        std::streamoff offset = static_cast<std::streamoff>(page_id) * PAGE_SIZE;
        file_.clear();
        file_.seekg(offset, std::ios::beg);
        file_.read(out.data(), PAGE_SIZE);
        std::streamsize n = file_.gcount();
        if (n < static_cast<std::streamsize>(PAGE_SIZE)) {
            std::memset(out.data() + n, 0, PAGE_SIZE - n);
            file_.clear();
        }
    }

    void WritePage(PageId page_id, const PageData& buf) {
        std::streamoff offset = static_cast<std::streamoff>(page_id) * PAGE_SIZE;
        file_.clear();
        file_.seekp(offset, std::ios::beg);
        file_.write(buf.data(), PAGE_SIZE);
        file_.flush();
    }

private:
    std::string filename_;
    std::fstream file_;
};

// --- Layer 3: Buffer Pool Frame & Manager ---
struct Frame {
    PageId page_id = INVALID_PAGE_ID;
    PageData data{};
    int pin_count = 0;         // > 0 means currently locked by an operation
    bool is_dirty = false;     // true means modified in RAM, not yet flushed to disk
    uint64_t last_used = 0;    // Logical clock tick for LRU eviction
};

class BufferPoolManager {
public:
    explicit BufferPoolManager(DiskManager& disk) : disk_(disk) {}

    // Fetch a page into RAM (pins it so it cannot be evicted while in use)
    PageData* FetchPage(PageId page_id) {
        ++clock_;

        // 1. Check if page is already resident in RAM (Cache Hit)
        auto it = page_table_.find(page_id);
        if (it != page_table_.end()) {
            size_t frame_idx = it->second;
            Frame& f = frames_[frame_idx];
            ++f.pin_count;
            f.last_used = clock_;
            ++hits_;
            std::cout << "[HIT ] Page P" << page_id << " found in Slot " << frame_idx << "\n";
            return &f.data;
        }

        // 2. Cache Miss: find an empty slot or evict the Least Recently Used (LRU) unpinned slot
        ++misses_;
        size_t victim_idx = FindVictimFrame();
        Frame& victim = frames_[victim_idx];

        if (victim.page_id != INVALID_PAGE_ID) {
            std::cout << "[EVICT] Slot " << victim_idx << " (P" << victim.page_id
                      << ", dirty=" << victim.is_dirty << ")\n";
            if (victim.is_dirty) {
                disk_.WritePage(victim.page_id, victim.data);
                std::cout << "[FLUSH] Wrote dirty Page P" << victim.page_id << " to disk\n";
            }
            page_table_.erase(victim.page_id);
        }

        // 3. Load requested page from disk into the chosen frame
        disk_.ReadPage(page_id, victim.data);
        victim.page_id = page_id;
        victim.pin_count = 1;
        victim.is_dirty = false;
        victim.last_used = clock_;
        page_table_[page_id] = victim_idx;

        std::cout << "[MISS] Loaded Page P" << page_id << " into Slot " << victim_idx << "\n";
        return &victim.data;
    }

    // Release lock on a page when done reading/writing it
    void UnpinPage(PageId page_id, bool is_dirty) {
        auto it = page_table_.find(page_id);
        if (it == page_table_.end()) return;
        Frame& f = frames_[it->second];
        if (f.pin_count > 0) --f.pin_count;
        if (is_dirty) f.is_dirty = true;
    }

    void PrintStats() const {
        std::cout << "\n--- Buffer Pool State (" << hits_ << "H / " << misses_ << "M) ---\n";
        for (size_t i = 0; i < POOL_SIZE; ++i) {
            const Frame& f = frames_[i];
            std::cout << "Slot " << i << ": ";
            if (f.page_id == INVALID_PAGE_ID) {
                std::cout << "[EMPTY]\n";
            } else {
                std::cout << "P" << f.page_id
                          << " | " << (f.is_dirty ? "DIRTY" : "CLEAN")
                          << " | pin=" << f.pin_count
                          << " | lru_tick=" << f.last_used << "\n";
            }
        }
    }

private:
    size_t FindVictimFrame() {
        // First look for an unused frame
        for (size_t i = 0; i < POOL_SIZE; ++i) {
            if (frames_[i].page_id == INVALID_PAGE_ID) return i;
        }
        // Otherwise pick unpinned frame with smallest last_used tick (LRU)
        size_t best_idx = POOL_SIZE;
        uint64_t oldest_tick = std::numeric_limits<uint64_t>::max();
        for (size_t i = 0; i < POOL_SIZE; ++i) {
            if (frames_[i].pin_count == 0 && frames_[i].last_used < oldest_tick) {
                oldest_tick = frames_[i].last_used;
                best_idx = i;
            }
        }
        if (best_idx == POOL_SIZE) {
            throw std::runtime_error("BufferPool full: all 4 frames are pinned!");
        }
        return best_idx;
    }

    DiskManager& disk_;
    std::array<Frame, POOL_SIZE> frames_{};
    std::unordered_map<PageId, size_t> page_table_; // page_id -> frame index (0..3)
    uint64_t clock_ = 0;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
};

int main() {
    DiskManager disk("pool_test.db");
    BufferPoolManager bpm(disk);

    // Load 4 pages (fills all 4 slots: P0, P1, P2, P3)
    for (PageId id = 0; id < 4; ++id) {
        PageData* p = bpm.FetchPage(id);
        std::string label = "Data inside P" + std::to_string(id);
        std::memcpy(p->data(), label.c_str(), label.size() + 1);
        // Mark P0 as DIRTY, leave P1..P3 CLEAN
        bpm.UnpinPage(id, /*is_dirty=*/(id == 0));
    }

    // Touch P0 again so P0 is NO LONGER the oldest; now P1 is the LRU victim!
    bpm.FetchPage(0);
    bpm.UnpinPage(0, false);

    // Fetch a 5th page (P4) -> forces eviction of P1 (Slot 1)!
    bpm.FetchPage(4);
    bpm.UnpinPage(4, false);

    bpm.PrintStats();
    return 0;
}