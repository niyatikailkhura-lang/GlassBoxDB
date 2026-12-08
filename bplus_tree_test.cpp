#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::size_t POOL_SIZE = 4;
constexpr std::size_t MAX_KEYS = 3; // Order-4 B+ Tree: max 3 keys, 4 children
using PageId = std::uint32_t;
constexpr PageId INVALID_PAGE_ID = 0xFFFFFFFF;
using PageData = std::array<char, PAGE_SIZE>;

// --- Layer 1: DiskManager ---
class DiskManager {
public:
    explicit DiskManager(const std::string& filename) : filename_(filename) {
        std::ofstream create(filename_, std::ios::binary | std::ios::trunc);
        create.close();
        file_.open(filename_, std::ios::binary | std::ios::in | std::ios::out);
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

// --- Layer 3: BufferPoolManager ---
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

// --- Layer 2 & 4: Node Layouts (Leaf + Internal) ---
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
    int32_t keys[MAX_KEYS];          // Routing keys (e.g., [30, 50])
    PageId children[MAX_KEYS + 1];   // Child page IDs (up to 4 children)
};

// --- Layer 4: Order-4 B+ Tree Engine ---
class BPlusTree {
public:
    explicit BPlusTree(BufferPoolManager& bpm) : bpm_(bpm) {
        PageData* raw = bpm_.NewPage(root_id_);
        auto* root = reinterpret_cast<LeafPage*>(raw->data());
        *root = LeafPage{};
        bpm_.UnpinPage(root_id_, true);
    }

    std::optional<std::string> Get(int32_t key) {
        PageId leaf_id = FindLeafPage(key);
        PageData* raw = bpm_.FetchPage(leaf_id);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());

        std::optional<std::string> result = std::nullopt;
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                result = std::string(leaf->entries[i].value);
                break;
            }
        }
        bpm_.UnpinPage(leaf_id, false);
        return result;
    }

    void Put(int32_t key, const std::string& val) {
        PageId leaf_id = FindLeafPage(key);
        PageData* raw = bpm_.FetchPage(leaf_id);
        auto* leaf = reinterpret_cast<LeafPage*>(raw->data());

        // Case 1: Update existing key in-place
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->entries[i].key == key) {
                std::memset(leaf->entries[i].value, 0, 32);
                std::strncpy(leaf->entries[i].value, val.c_str(), 31);
                bpm_.UnpinPage(leaf_id, true);
                return;
            }
        }

        // Case 2: Leaf has a FREE SLOT (< 3 keys) -> insert directly
        if (leaf->num_keys < MAX_KEYS) {
            InsertIntoLeaf(leaf, key, val);
            bpm_.UnpinPage(leaf_id, true);
            return;
        }

        // Case 3: Leaf is FULL (3 keys) -> SPLIT!
        std::cout << "[SPLIT] Leaf P" << leaf_id << " overflowed on key " << key << "!\n";

        // Collect all 4 items in sorted order
        std::vector<LeafEntry> temp(leaf->entries, leaf->entries + MAX_KEYS);
        LeafEntry incoming{key, {}};
        std::strncpy(incoming.value, val.c_str(), 31);
        temp.push_back(incoming);
        std::sort(temp.begin(), temp.end(), [](const LeafEntry& a, const LeafEntry& b) {
            return a.key < b.key;
        });

        // Allocate right-hand sibling leaf
        PageId new_leaf_id;
        PageData* new_raw = bpm_.NewPage(new_leaf_id);
        auto* new_leaf = reinterpret_cast<LeafPage*>(new_raw->data());
        *new_leaf = LeafPage{};

        // Left leaf keeps first 2 items; Right leaf gets last 2 items
        leaf->num_keys = 2;
        leaf->entries[0] = temp[0];
        leaf->entries[1] = temp[1];

        new_leaf->num_keys = 2;
        new_leaf->entries[0] = temp[2];
        new_leaf->entries[1] = temp[3];

        // Wire up horizontal Leaf Chain (old -> new -> old_next)
        new_leaf->next_leaf = leaf->next_leaf;
        leaf->next_leaf = new_leaf_id;

        int32_t promoted_key = new_leaf->entries[0].key;
        bpm_.UnpinPage(leaf_id, true);
        bpm_.UnpinPage(new_leaf_id, true);

        // Promote separator key into parent internal node
        InsertIntoParent(leaf_id, promoted_key, new_leaf_id);
    }

    void PrintTree() {
        std::cout << "\n=== B+ Tree Structure (Root = P" << root_id_ << ") ===\n";
        PageData* raw = bpm_.FetchPage(root_id_);
        uint8_t is_leaf = static_cast<uint8_t>((*raw)[0]);

        if (is_leaf) {
            auto* leaf = reinterpret_cast<LeafPage*>(raw->data());
            PrintLeaf(root_id_, leaf);
            bpm_.UnpinPage(root_id_, false);
            return;
        }

        auto* root = reinterpret_cast<InternalPage*>(raw->data());
        std::cout << "[INTERNAL ROOT P" << root_id_ << "] Keys: ";
        for (uint16_t i = 0; i < root->num_keys; ++i) std::cout << root->keys[i] << " ";
        std::cout << "\n";

        for (uint16_t i = 0; i <= root->num_keys; ++i) {
            PageId child_id = root->children[i];
            PageData* c_raw = bpm_.FetchPage(child_id);
            auto* leaf = reinterpret_cast<LeafPage*>(c_raw->data());
            std::cout << "  -> ";
            PrintLeaf(child_id, leaf);
            bpm_.UnpinPage(child_id, false);
        }
        bpm_.UnpinPage(root_id_, false);
    }

private:
    PageId FindLeafPage(int32_t key) {
        PageId curr = root_id_;
        while (true) {
            PageData* raw = bpm_.FetchPage(curr);
            uint8_t is_leaf = static_cast<uint8_t>((*raw)[0]);
            if (is_leaf) {
                bpm_.UnpinPage(curr, false);
                return curr;
            }
            auto* node = reinterpret_cast<InternalPage*>(raw->data());
            uint16_t idx = 0;
            while (idx < node->num_keys && key >= node->keys[idx]) {
                ++idx;
            }
            PageId next_child = node->children[idx];
            bpm_.UnpinPage(curr, false);
            curr = next_child;
        }
    }

    void InsertIntoLeaf(LeafPage* leaf, int32_t key, const std::string& val) {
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

    void InsertIntoParent(PageId left_id, int32_t key, PageId right_id) {
        // If the old root just split, create a brand-new Internal Root node!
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
            std::cout << "[ROOT ] Created new Internal Root P" << root_id_
                      << " with routing key " << key << "\n";
            return;
        }

        // Otherwise insert into existing Internal Root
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

    void PrintLeaf(PageId id, const LeafPage* leaf) const {
        std::cout << "[LEAF P" << id << "] (next="
                  << (leaf->next_leaf == INVALID_PAGE_ID ? "NULL" : "P" + std::to_string(leaf->next_leaf))
                  << "): ";
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            std::cout << leaf->entries[i].key << ":" << leaf->entries[i].value << "  ";
        }
        std::cout << "\n";
    }

    BufferPoolManager& bpm_;
    PageId root_id_ = INVALID_PAGE_ID;
};

int main() {
    DiskManager disk("btree_test.db");
    BufferPoolManager bpm(disk);
    BPlusTree tree(bpm);

    // Insert the exact 6 records from your GlassBox DB screenshot!
    tree.Put(10, "Laptop");
    tree.Put(20, "Monitor");
    tree.Put(30, "Keyboard");
    tree.Put(40, "Mouse");     // Triggers 1st split -> creates Internal Root!
    tree.Put(50, "GPU");
    tree.Put(60, "Tablet");    // Triggers 2nd split -> adds key 50 to Root!

    tree.PrintTree();

    std::cout << "\nGET 40 -> " << tree.Get(40).value_or("NOT FOUND") << "\n";
    std::cout << "GET 60 -> " << tree.Get(60).value_or("NOT FOUND") << "\n";
    return 0;
}