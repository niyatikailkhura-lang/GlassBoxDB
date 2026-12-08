#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::uint32_t INVALID_PAGE_ID = 0xFFFFFFFF;
constexpr std::size_t MAX_LEAF_KEYS = 3; // Order-4 B+ Tree holds max 3 keys per node

struct LeafEntry {
    int32_t key;
    char value[32]; // Fixed 32-byte value for clean binary serialization
};

// This struct maps directly onto the 4,096 bytes of a Leaf Page
struct alignas(8) LeafPage {
    uint8_t is_leaf = 1;                  // 1 = Leaf, 0 = Internal
    uint16_t num_keys = 0;                // How many slots are currently filled (0..3)
    uint32_t next_leaf = INVALID_PAGE_ID; // Leaf chain pointer (e.g., P1 -> P2 -> P4)
    LeafEntry entries[MAX_LEAF_KEYS];     // The 3 key-value slots

    // Helper: cast raw 4096-byte disk buffer into a LeafPage pointer
    static LeafPage* FromBuffer(std::array<char, PAGE_SIZE>& buf) {
        return reinterpret_cast<LeafPage*>(buf.data());
    }

    // Insert a key-value pair in sorted order (returns false if page is full)
    bool Insert(int32_t key, const std::string& val) {
        // 1. Check if key already exists -> overwrite in-place
        for (uint16_t i = 0; i < num_keys; ++i) {
            if (entries[i].key == key) {
                std::memset(entries[i].value, 0, sizeof(entries[i].value));
                std::strncpy(entries[i].value, val.c_str(), sizeof(entries[i].value) - 1);
                return true;
            }
        }

        // 2. If all 3 slots are full, caller must SPLIT this page!
        if (num_keys >= MAX_LEAF_KEYS) {
            return false;
        }

        // 3. Shift larger keys right to keep entries sorted
        int pos = num_keys;
        while (pos > 0 && entries[pos - 1].key > key) {
            entries[pos] = entries[pos - 1];
            --pos;
        }

        entries[pos].key = key;
        std::memset(entries[pos].value, 0, sizeof(entries[pos].value));
        std::strncpy(entries[pos].value, val.c_str(), sizeof(entries[pos].value) - 1);
        ++num_keys;
        return true;
    }

    // Lookup a key inside this leaf page
    std::optional<std::string> Get(int32_t key) const {
        for (uint16_t i = 0; i < num_keys; ++i) {
            if (entries[i].key == key) {
                return std::string(entries[i].value);
            }
        }
        return std::nullopt;
    }
};

// Compile-time guarantee that LeafPage never exceeds 4096 bytes
static_assert(sizeof(LeafPage) <= PAGE_SIZE, "LeafPage exceeds 4 KiB!");

int main() {
    std::array<char, PAGE_SIZE> raw_disk_page{};

    // Overlay LeafPage structure directly onto the 4096-byte array
    LeafPage* p1 = LeafPage::FromBuffer(raw_disk_page);
    *p1 = LeafPage{}; // Initialize header fields

    // Insert keys out of order to verify sorted slot placement
    std::cout << "Insert 20: " << p1->Insert(20, "Monitor") << "\n";
    std::cout << "Insert 10: " << p1->Insert(10, "Laptop") << "\n";
    std::cout << "Insert 30: " << p1->Insert(30, "Keyboard") << "\n";
    std::cout << "Insert 40 (should fail - full!): " << p1->Insert(40, "Mouse") << "\n";

    std::cout << "\n--- Page P1 Slots (" << p1->num_keys << "/3) ---\n";
    for (uint16_t i = 0; i < p1->num_keys; ++i) {
        std::cout << "Slot " << i << ": " << p1->entries[i].key
                  << " -> " << p1->entries[i].value << "\n";
    }
    return 0;
}