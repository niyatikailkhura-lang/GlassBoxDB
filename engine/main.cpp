#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")

#include <algorithm>
#include <array>
#include <cctype>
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
#include <utility>
#include <vector>

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::size_t POOL_SIZE = 4;
constexpr std::size_t MAX_KEYS = 3; // Order-4 B+ Tree
using PageId = std::uint32_t;
constexpr PageId INVALID_PAGE_ID = 0xFFFFFFFF;
using PageData = std::array<char, PAGE_SIZE>;

struct TraceEvent {
    std::string type;
    std::string detail;
};

// ============================================================================
// LAYER 1: DISK MANAGER (4,096-byte binary blocks)
// ============================================================================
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

    PageId NumPages() {
        file_.clear();
        file_.seekg(0, std::ios::end);
        return static_cast<PageId>(file_.tellg() / PAGE_SIZE);
    }

    PageId AllocatePage() {
        PageId new_id = NumPages();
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

    void ResetFile() {
        file_.close();
        std::ofstream trunc(filename_, std::ios::binary | std::ios::trunc);
        trunc.close();
        file_.open(filename_, std::ios::binary | std::ios::in | std::ios::out);
    }

private:
    std::string filename_;
    std::fstream file_;
};

// ============================================================================
// LAYER 3: BUFFER POOL MANAGER (4 Frames, Pinning, Dirty Tracking, LRU)
// ============================================================================
struct Frame {
    PageId page_id = INVALID_PAGE_ID;
    PageData data{};
    int pin_count = 0;
    bool is_dirty = false;
    uint64_t last_used = 0;
};

class BufferPoolManager {
public:
    BufferPoolManager(DiskManager& disk, std::vector<TraceEvent>& trace)
        : disk_(disk), trace_(trace) {}

    PageData* NewPage(PageId& out_id) {
        out_id = disk_.AllocatePage();
        trace_.push_back({"PAGE_ALLOC", "Allocated new 4KB page P" + std::to_string(out_id)});
        return FetchPage(out_id);
    }

    PageData* FetchPage(PageId page_id) {
        ++clock_;
        auto it = page_table_.find(page_id);
        if (it != page_table_.end()) {
            Frame& f = frames_[it->second];
            ++f.pin_count;
            f.last_used = clock_;
            ++hits_;
            trace_.push_back({"CACHE_HIT", "P" + std::to_string(page_id) + " in Slot " + std::to_string(it->second)});
            return &f.data;
        }

        ++misses_;
        size_t victim_idx = FindVictimFrame();
        Frame& victim = frames_[victim_idx];

        if (victim.page_id != INVALID_PAGE_ID) {
            trace_.push_back({"LRU_EVICT", "Evicted P" + std::to_string(victim.page_id) +
                              " from Slot " + std::to_string(victim_idx) +
                              (victim.is_dirty ? " (flushed DIRTY)" : " (CLEAN)")});
            if (victim.is_dirty) {
                disk_.WritePage(victim.page_id, victim.data);
            }
            page_table_.erase(victim.page_id);
        }

        disk_.ReadPage(page_id, victim.data);
        victim.page_id = page_id;
        victim.pin_count = 1;
        victim.is_dirty = false;
        victim.last_used = clock_;
        page_table_[page_id] = victim_idx;

        trace_.push_back({"CACHE_MISS", "Loaded P" + std::to_string(page_id) + " into Slot " + std::to_string(victim_idx)});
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

    void SimulatePowerCut() {
        for (auto& f : frames_) f = Frame{};
        page_table_.clear();
        clock_ = 0;
        trace_.push_back({"POWER_CUT", "Wiped all 4 RAM frames without flushing dirty pages"});
    }

    const std::array<Frame, POOL_SIZE>& Frames() const { return frames_; }
    uint64_t Hits() const { return hits_; }
    uint64_t Misses() const { return misses_; }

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
        if (best == POOL_SIZE) throw std::runtime_error("All 4 buffer pool frames are pinned!");
        return best;
    }

    DiskManager& disk_;
    std::vector<TraceEvent>& trace_;
    std::array<Frame, POOL_SIZE> frames_{};
    std::unordered_map<PageId, size_t> page_table_;
    uint64_t clock_ = 0;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
};

// ============================================================================
// LAYER 2 & 4: PAGE LAYOUTS & ORDER-4 B+ TREE
// ============================================================================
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

struct alignas(8) InternalPage {
    uint8_t is_leaf = 0;
    uint16_t num_keys = 0;
    int32_t keys[MAX_KEYS];
    PageId children[MAX_KEYS + 1];
};

// ============================================================================
// LAYER 5: WRITE-AHEAD LOG (WAL)
// ============================================================================
struct WalRecord {
    uint64_t lsn;
    std::string op;
    int32_t key;
    std::string val;
};

class WriteAheadLog {
public:
    explicit WriteAheadLog(const std::string& filename) : filename_(filename) {
        LoadExisting();
        out_.open(filename_, std::ios::app);
        if (!out_.is_open()) throw std::runtime_error("Cannot open WAL: " + filename_);
    }

    uint64_t AppendPut(int32_t key, const std::string& val) {
        ++lsn_;
        out_ << lsn_ << " PUT " << key << " " << val << "\n";
        out_.flush();
        records_.push_back({lsn_, "PUT", key, val});
        return lsn_;
    }

    uint64_t AppendDelete(int32_t key) {
        ++lsn_;
        out_ << lsn_ << " DELETE " << key << " -\n";
        out_.flush();
        records_.push_back({lsn_, "DELETE", key, "-"});
        return lsn_;
    }

    uint64_t AppendCheckpoint(int flushed_count) {
        ++lsn_;
        std::string tag = "FLUSHED_" + std::to_string(flushed_count);
        out_ << lsn_ << " CHECKPOINT 0 " << tag << "\n";
        out_.flush();
        records_.push_back({lsn_, "CHECKPOINT", 0, tag});
        return lsn_;
    }

    void Reset() {
        out_.close();
        std::ofstream trunc(filename_, std::ios::trunc);
        trunc.close();
        out_.open(filename_, std::ios::app);
        records_.clear();
        lsn_ = 0;
    }

    uint64_t CurrentLSN() const { return lsn_; }
    const std::vector<WalRecord>& Records() const { return records_; }

private:
    void LoadExisting() {
        std::ifstream in(filename_);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            std::istringstream iss(line);
            WalRecord rec;
            if (iss >> rec.lsn >> rec.op >> rec.key >> rec.val) {
                records_.push_back(rec);
                lsn_ = std::max(lsn_, rec.lsn);
            }
        }
    }

    std::string filename_;
    std::ofstream out_;
    uint64_t lsn_ = 0;
    std::vector<WalRecord> records_;
};

// ============================================================================
// UNIFIED GLASSBOX DB ENGINE
// ============================================================================
class GlassBoxEngine {
public:
    GlassBoxEngine(const std::string& db_path, const std::string& wal_path)
        : disk_(db_path), bpm_(disk_, trace_), wal_(wal_path) {
        if (disk_.NumPages() == 0) {
            PageData* raw = bpm_.NewPage(root_id_);
            auto* root = reinterpret_cast<LeafPage*>(raw->data());
            *root = LeafPage{};
            bpm_.UnpinPage(root_id_, true);
            bpm_.FlushAll();
        } else {
            root_id_ = FindRootOnDisk();
        }
    }

    std::string ExecuteCommand(const std::string& raw_cmd) {
        trace_.clear();
        std::istringstream iss(raw_cmd);
        std::string cmd;
        iss >> cmd;
        for (auto& c : cmd) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

        if (cmd == "PUT") {
            int32_t key;
            std::string val;
            if (!(iss >> key >> val)) return "ERR: Usage PUT <int_key> <word_value>";
            uint64_t lsn = wal_.AppendPut(key, val);
            trace_.push_back({"WAL_APPEND", "LSN " + std::to_string(lsn) + ": PUT " + std::to_string(key) + " " + val});
            PutInternal(key, val);
            return "OK: PUT " + std::to_string(key) + " -> " + val + " (LSN " + std::to_string(lsn) + ")";
        }
        if (cmd == "GET") {
            int32_t key;
            if (!(iss >> key)) return "ERR: Usage GET <int_key>";
            auto res = GetInternal(key);
            return res ? ("FOUND: " + std::to_string(key) + " -> " + *res)
                       : ("NOT_FOUND: Key " + std::to_string(key));
        }
        if (cmd == "DELETE" || cmd == "DEL") {
            int32_t key;
            if (!(iss >> key)) return "ERR: Usage DELETE <int_key>";
            if (!GetInternal(key)) {
                return "NOT_FOUND: Key " + std::to_string(key) + " does not exist";
            }
            trace_.clear(); // Keep trace focused on the actual delete steps
            uint64_t lsn = wal_.AppendDelete(key);
            trace_.push_back({"WAL_APPEND", "LSN " + std::to_string(lsn) + ": DELETE " + std::to_string(key)});
            DeleteInternal(key);
            return "OK: DELETED key " + std::to_string(key) + " (LSN " + std::to_string(lsn) + ")";
        }
        if (cmd == "SCAN") {
            int32_t start_key, end_key;
            if (!(iss >> start_key >> end_key)) return "ERR: Usage SCAN <start_key> <end_key>";
            if (start_key > end_key) return "ERR: start_key must be <= end_key";
            auto results = ScanInternal(start_key, end_key);
            if (results.empty()) {
                return "SCAN [" + std::to_string(start_key) + ".." + std::to_string(end_key) + "]: 0 keys found";
            }
            std::string summary = "SCAN [" + std::to_string(start_key) + ".." + std::to_string(end_key) + "] (" + std::to_string(results.size()) + " keys): ";
            for (size_t i = 0; i < results.size(); ++i) {
                if (i > 0) summary += ", ";
                summary += std::to_string(results[i].first) + ":\"" + results[i].second + "\"";
            }
            return summary;
        }
        if (cmd == "CHECKPOINT") {
            std::vector<PageId> dirty_pages;
            for (const auto& f : bpm_.Frames()) {
                if (f.page_id != INVALID_PAGE_ID && f.is_dirty) {
                    dirty_pages.push_back(f.page_id);
                }
            }

            if (dirty_pages.empty()) {
                trace_.push_back({"CHECKPOINT", "All RAM frames already clean (0 pages flushed)"});
                return "OK: CHECKPOINT (0 dirty pages flushed)";
            }

            bpm_.FlushAll();
            uint64_t lsn = wal_.AppendCheckpoint(static_cast<int>(dirty_pages.size()));

            std::string page_list;
            for (size_t i = 0; i < dirty_pages.size(); ++i) {
                if (i > 0) page_list += ", ";
                page_list += "P" + std::to_string(dirty_pages[i]);
            }
            trace_.push_back({"WAL_APPEND", "LSN " + std::to_string(lsn) + ": CHECKPOINT"});
            trace_.push_back({"DISK_FLUSH", "Flushed " + page_list + " to glassbox.db"});
            return "OK: CHECKPOINT flushed " + page_list + " (LSN " + std::to_string(lsn) + ")";
        }
        if (cmd == "CRASH") {
            bpm_.SimulatePowerCut();
            root_id_ = FindRootOnDisk();
            return "CRASHED: RAM Buffer Pool wiped! Unflushed dirty pages lost.";
        }
        if (cmd == "RECOVER") {
            trace_.push_back({"RECOVERY_START", "Replaying " + std::to_string(wal_.Records().size()) + " WAL records"});
            disk_.ResetFile();
            bpm_.SimulatePowerCut();
            trace_.clear();
            PageData* raw = bpm_.NewPage(root_id_);
            *reinterpret_cast<LeafPage*>(raw->data()) = LeafPage{};
            bpm_.UnpinPage(root_id_, true);
            bpm_.FlushAll();

            for (const auto& rec : wal_.Records()) {
                if (rec.op == "PUT") {
                    trace_.push_back({"WAL_REDO", "LSN " + std::to_string(rec.lsn) + ": PUT " + std::to_string(rec.key) + " " + rec.val});
                    PutInternal(rec.key, rec.val);
                } else if (rec.op == "DELETE") {
                    trace_.push_back({"WAL_REDO", "LSN " + std::to_string(rec.lsn) + ": DELETE " + std::to_string(rec.key)});
                    DeleteInternal(rec.key);
                }
            }
            bpm_.FlushAll();
            return "RECOVERED: Replayed " + std::to_string(wal_.Records().size()) + " records & flushed to disk.";
        }
        if (cmd == "RESET") {
            wal_.Reset();
            disk_.ResetFile();
            bpm_.SimulatePowerCut();
            trace_.clear();
            PageData* raw = bpm_.NewPage(root_id_);
            *reinterpret_cast<LeafPage*>(raw->data()) = LeafPage{};
            bpm_.UnpinPage(root_id_, true);
            bpm_.FlushAll();
            return "RESET: Cleared data.db, wal.log, and Buffer Pool.";
        }
        return "ERR: Unknown command. Try PUT, GET, DELETE, SCAN, CHECKPOINT, CRASH, RECOVER, or RESET.";
    }

    std::string ToJson(const std::string& last_status) {
        std::ostringstream out;
        out << "{";
        out << "\"status\":\"" << EscapeJson(last_status) << "\",";
        out << "\"rootPageId\":" << root_id_ << ",";
        out << "\"walLsn\":" << wal_.CurrentLSN() << ",";
        out << "\"hits\":" << bpm_.Hits() << ",";
        out << "\"misses\":" << bpm_.Misses() << ",";

        // Buffer Pool Frames
        out << "\"bufferPool\":[";
        const auto& frames = bpm_.Frames();
        for (size_t i = 0; i < POOL_SIZE; ++i) {
            if (i > 0) out << ",";
            out << "{\"slot\":" << i << ",";
            if (frames[i].page_id == INVALID_PAGE_ID) {
                out << "\"pageId\":null,\"dirty\":false,\"pinCount\":0,\"lastUsed\":0";
            } else {
                out << "\"pageId\":" << frames[i].page_id
                    << ",\"dirty\":" << (frames[i].is_dirty ? "true" : "false")
                    << ",\"pinCount\":" << frames[i].pin_count
                    << ",\"lastUsed\":" << frames[i].last_used;
            }
            out << "}";
        }
        out << "],";

        // Pages on Disk (inspecting resident RAM pages so dirty state is visible)
        PageId total_pages = disk_.NumPages();
        out << "\"pages\":[";
        for (PageId pid = 0; pid < total_pages; ++pid) {
            if (pid > 0) out << ",";
            PageData buf{};
            bool in_ram = false;
            for (const auto& f : frames) {
                if (f.page_id == pid) {
                    buf = f.data;
                    in_ram = true;
                    break;
                }
            }
            if (!in_ram) disk_.ReadPage(pid, buf);

            uint8_t is_leaf = static_cast<uint8_t>(buf[0]);
            out << "{\"pageId\":" << pid << ",\"isLeaf\":" << (is_leaf ? "true" : "false") << ",";
            if (is_leaf) {
                auto* leaf = reinterpret_cast<LeafPage*>(buf.data());
                out << "\"nextLeaf\":" << (leaf->next_leaf == INVALID_PAGE_ID ? -1 : static_cast<int>(leaf->next_leaf)) << ",";
                out << "\"entries\":[";
                for (uint16_t k = 0; k < leaf->num_keys; ++k) {
                    if (k > 0) out << ",";
                    out << "{\"key\":" << leaf->entries[k].key
                        << ",\"value\":\"" << EscapeJson(leaf->entries[k].value) << "\"}";
                }
                out << "]";
            } else {
                auto* node = reinterpret_cast<InternalPage*>(buf.data());
                out << "\"keys\":[";
                for (uint16_t k = 0; k < node->num_keys; ++k) {
                    if (k > 0) out << ",";
                    out << node->keys[k];
                }
                out << "],\"children\":[";
                for (uint16_t c = 0; c <= node->num_keys; ++c) {
                    if (c > 0) out << ",";
                    out << node->children[c];
                }
                out << "]";
            }
            out << "}";
        }
        out << "],";

        // WAL Records
        out << "\"wal\":[";
        const auto& recs = wal_.Records();
        for (size_t i = 0; i < recs.size(); ++i) {
            if (i > 0) out << ",";
            out << "{\"lsn\":" << recs[i].lsn
                << ",\"op\":\"" << recs[i].op
                << "\",\"key\":" << recs[i].key
                << ",\"value\":\"" << EscapeJson(recs[i].val) << "\"}";
        }
        out << "],";

        // Causal Execution Trace
        out << "\"trace\":[";
        for (size_t i = 0; i < trace_.size(); ++i) {
            if (i > 0) out << ",";
            out << "{\"type\":\"" << EscapeJson(trace_[i].type)
                << "\",\"detail\":\"" << EscapeJson(trace_[i].detail) << "\"}";
        }
        out << "]";
        out << "}";
        return out.str();
    }

private:
    PageId FindRootOnDisk() {
        PageId n = disk_.NumPages();
        if (n == 0) return 0;
        for (PageId i = n; i > 0; --i) {
            PageData buf{};
            disk_.ReadPage(i - 1, buf);
            if (static_cast<uint8_t>(buf[0]) == 0) return i - 1;
        }
        return 0;
    }

    std::optional<std::string> GetInternal(int32_t key) {
        PageId leaf_id = FindLeafPage(key);
        PageData* raw = bpm_.FetchPage(leaf_id);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());
        std::optional<std::string> res = std::nullopt;
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                res = std::string(leaf->entries[i].value);
                break;
            }
        }
        bpm_.UnpinPage(leaf_id, false);
        return res;
    }

    bool DeleteInternal(int32_t key) {
        PageId leaf_id = FindLeafPage(key);
        PageData* raw = bpm_.FetchPage(leaf_id);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());

        int found_idx = -1;
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                found_idx = static_cast<int>(i);
                break;
            }
        }

        if (found_idx == -1) {
            bpm_.UnpinPage(leaf_id, false);
            return false;
        }

        for (uint16_t i = static_cast<uint16_t>(found_idx); i + 1 < leaf->num_keys; ++i) {
            leaf->entries[i] = leaf->entries[i + 1];
        }
        --leaf->num_keys;
        std::memset(&leaf->entries[leaf->num_keys], 0, sizeof(LeafEntry));

        trace_.push_back({"SLOT_DELETE", "Removed key " + std::to_string(key) + " from Leaf P" + std::to_string(leaf_id) + " & compacted slots"});
        bpm_.UnpinPage(leaf_id, true);
        return true;
    }

    std::vector<std::pair<int32_t, std::string>> ScanInternal(int32_t start_key, int32_t end_key) {
        std::vector<std::pair<int32_t, std::string>> out;
        PageId curr_leaf = FindLeafPage(start_key);

        while (curr_leaf != INVALID_PAGE_ID) {
            PageData* raw = bpm_.FetchPage(curr_leaf);
            auto* leaf = reinterpret_cast<LeafPage*>(raw->data());
            trace_.push_back({"LEAF_SCAN", "Scanning Leaf P" + std::to_string(curr_leaf)});

            bool reached_end = false;
            for (uint16_t i = 0; i < leaf->num_keys; ++i) {
                int32_t k = leaf->entries[i].key;
                if (k < start_key) continue;
                if (k > end_key) {
                    reached_end = true;
                    break;
                }
                out.emplace_back(k, std::string(leaf->entries[i].value));
            }

            PageId next = leaf->next_leaf;
            bpm_.UnpinPage(curr_leaf, false);

            if (reached_end || next == INVALID_PAGE_ID) break;
            trace_.push_back({"LEAF_HOP", "Followed next_leaf pointer P" + std::to_string(curr_leaf) + " -> P" + std::to_string(next)});
            curr_leaf = next;
        }
        return out;
    }

    void PutInternal(int32_t key, const std::string& val) {
        PageId leaf_id = FindLeafPage(key);
        PageData* raw = bpm_.FetchPage(leaf_id);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());

        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                std::memset(leaf->entries[i].value, 0, 32);
                std::strncpy(leaf->entries[i].value, val.c_str(), 31);
                bpm_.UnpinPage(leaf_id, true);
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
            bpm_.UnpinPage(leaf_id, true);
            return;
        }

        // Split full leaf
        trace_.push_back({"PAGE_SPLIT", "Leaf P" + std::to_string(leaf_id) + " overflowed on key " + std::to_string(key)});
        std::vector<LeafEntry> temp(leaf->entries, leaf->entries + MAX_KEYS);
        LeafEntry incoming{key, {}};
        std::strncpy(incoming.value, val.c_str(), 31);
        temp.push_back(incoming);
        std::sort(temp.begin(), temp.end(), [](const LeafEntry& a, const LeafEntry& b) { return a.key < b.key; });

        PageId new_leaf_id;
        PageData* new_raw = bpm_.NewPage(new_leaf_id);
        auto* new_leaf = reinterpret_cast<LeafPage*>(new_raw->data());
        *new_leaf = LeafPage{};

        leaf->num_keys = 2;
        leaf->entries[0] = temp[0];
        leaf->entries[1] = temp[1];

        new_leaf->num_keys = 2;
        new_leaf->entries[0] = temp[2];
        new_leaf->entries[1] = temp[3];

        new_leaf->next_leaf = leaf->next_leaf;
        leaf->next_leaf = new_leaf_id;

        int32_t promoted = new_leaf->entries[0].key;
        bpm_.UnpinPage(leaf_id, true);
        bpm_.UnpinPage(new_leaf_id, true);

        InsertIntoParent(leaf_id, promoted, new_leaf_id);
    }

    PageId FindLeafPage(int32_t key) {
        PageId curr = root_id_;
        while (true) {
            PageData* raw = bpm_.FetchPage(curr);
            if (static_cast<uint8_t>((*raw)[0]) == 1) {
                bpm_.UnpinPage(curr, false);
                return curr;
            }
            auto* node = reinterpret_cast<InternalPage*>(raw->data());
            uint16_t idx = 0;
            while (idx < node->num_keys && key >= node->keys[idx]) ++idx;
            PageId next = node->children[idx];
            bpm_.UnpinPage(curr, false);
            curr = next;
        }
    }

    void InsertIntoParent(PageId left_id, int32_t key, PageId right_id) {
        if (left_id == root_id_) {
            PageId new_root_id;
            PageData* raw = bpm_.NewPage(new_root_id);
            auto* root = reinterpret_cast<InternalPage*>(raw->data());
            *root = InternalPage{};
            root->num_keys = 1;
            root->keys[0] = key;
            root->children[0] = left_id;
            root->children[1] = right_id;
            root_id_ = new_root_id;
            bpm_.UnpinPage(new_root_id, true);
            trace_.push_back({"NEW_ROOT", "Promoted key " + std::to_string(key) + " to new Root P" + std::to_string(root_id_)});
            return;
        }
        PageData* raw = bpm_.FetchPage(root_id_);
        auto* root = reinterpret_cast<InternalPage*>(raw->data());
        int pos = root->num_keys;
        while (pos > 0 && root->keys[pos - 1] > key) {
            root->keys[pos] = root->keys[pos - 1];
            root->children[pos + 1] = root->children[pos];
            --pos;
        }
        root->keys[pos] = key;
        root->children[pos + 1] = right_id;
        ++root->num_keys;
        bpm_.UnpinPage(root_id_, true);
    }

    static std::string EscapeJson(const std::string& s) {
        std::string out;
        for (char c : s) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else out += c;
        }
        return out;
    }

    DiskManager disk_;
    BufferPoolManager bpm_;
    WriteAheadLog wal_;
    PageId root_id_ = 0;
    std::vector<TraceEvent> trace_;
};

// ============================================================================
// MINIMAL HTTP SERVER ON PORT 8080 (CORS ENABLED FOR REACT UI)
// ============================================================================
std::string UrlDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int val = std::stoi(s.substr(i + 1, 2), nullptr, 16);
            out += static_cast<char>(val);
            i += 2;
        } else if (s[i] == '+') {
            out += ' ';
        } else {
            out += s[i];
        }
    }
    return out;
}

int main() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }

    GlassBoxEngine engine("glassbox.db", "glassbox.wal");
    std::string last_status = "GlassBox DB C++20 Engine Ready";

    SOCKET server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(8080);

    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "Port 8080 is busy!\n";
        return 1;
    }
    listen(server_fd, 10);

    std::cout << "====================================================\n";
    std::cout << " GlassBox DB C++20 Storage Engine LIVE on :8080\n";
    std::cout << " Endpoints:\n";
    std::cout << "   GET /state\n";
    std::cout << "   GET /exec?cmd=PUT+10+Laptop\n";
    std::cout << "====================================================\n";

    while (true) {
        SOCKET client = accept(server_fd, nullptr, nullptr);
        if (client == INVALID_SOCKET) continue;

        char buf[4096]{};
        int bytes = recv(client, buf, sizeof(buf) - 1, 0);
        if (bytes > 0) {
            std::string req(buf, bytes);
            std::istringstream req_stream(req);
            std::string method, path;
            req_stream >> method >> path;

            if (method == "OPTIONS") {
                std::string resp =
                    "HTTP/1.1 204 No Content\r\n"
                    "Access-Control-Allow-Origin: *\r\n"
                    "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                    "Access-Control-Allow-Headers: Content-Type\r\n\r\n";
                send(client, resp.c_str(), static_cast<int>(resp.size()), 0);
            } else {
                if (path.rfind("/exec?cmd=", 0) == 0) {
                    std::string cmd = UrlDecode(path.substr(10));
                    last_status = engine.ExecuteCommand(cmd);
                    std::cout << "[CMD] " << cmd << "  -->  " << last_status << "\n";
                }
                std::string body = engine.ToJson(last_status);
                std::ostringstream resp;
                resp << "HTTP/1.1 200 OK\r\n"
                     << "Content-Type: application/json\r\n"
                     << "Access-Control-Allow-Origin: *\r\n"
                     << "Content-Length: " << body.size() << "\r\n\r\n"
                     << body;
                std::string resp_str = resp.str();
                send(client, resp_str.c_str(), static_cast<int>(resp_str.size()), 0);
            }
        }
        closesocket(client);
    }

    WSACleanup();
    return 0;
}