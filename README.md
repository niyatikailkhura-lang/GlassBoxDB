# GlassBox DB

**GlassBox DB** is a from-scratch **C++20 embedded key-value storage engine** paired with an interactive **React + SVG internals visualizer**. Every storage operation emits a real-time **Causal Execution Trace** that visualizes 4 KB binary page mutations, LRU buffer pool caching, B+ Tree splits, linked-leaf range scans, and ARIES-style Write-Ahead Log (WAL) crash recovery.

---

## Architecture

```text
+-----------------------------------------------------------------------+
|                     React + Vite Dashboard (:5173)                    |
|  Command Console · LRU Buffer Pool · Causal Trace · SVG B+ Tree       |
+-----------------------------------+-----------------------------------+
                                    | HTTP / JSON (/state, /exec?cmd=)
+-----------------------------------v-----------------------------------+
|                C++20 Storage Engine & HTTP Server (:8080)             |
|                                                                       |
|  1. Write-Ahead Log (glassbox.wal)  --> LSN-ordered durability        |
|  2. Order-4 B+ Tree                 --> Splits, routing, scans        |
|  3. 4-Frame RAM Buffer Pool         --> Pinning, Dirty, LRU Clock     |
|  4. 4,096-Byte Disk Manager         --> Binary offset page I/O        |
+-----------------------------------------------------------------------+
```

### Core Storage Engine Layers (`engine/main.cpp`)
* **Disk Manager (`4,096-Byte Binary Pages`):** Manages fixed-size `4 KB` disk blocks in `glassbox.db` using direct byte-offset reads and writes (`std::fstream`).
* **Buffer Pool Manager (`4 RAM Frames · LRU`):** Caches up to `4` pages in volatile RAM using an unordered page table, frame pin counts, dirty-page tracking, and a clock-based **LRU eviction** policy.
* **Order-4 B+ Tree (`MAX_KEYS = 3`):**
  * Separates `InternalPage` routing signposts from `LeafPage` data blocks (`LeafEntry` with `int32_t` keys and 32-byte values).
  * Automatically splits overflowing leaf pages down the middle and promotes median routing keys to a new root signpost.
  * Links sibling leaf pages via horizontal `next_leaf` pointers for $O(\log_B N + K)$ range scans (`SCAN`) without climbing back up the tree.
  * Supports in-place slot compaction on `DELETE`.
* **Write-Ahead Log (`glassbox.wal`):** Enforces write-ahead durability by flushing `PUT`, `DELETE`, and `CHECKPOINT` Log Sequence Number (LSN) records to disk before mutating dirty frames in RAM—enabling deterministic state reconstruction after a simulated power cut (`CRASH` -> `RECOVER`).
* **Embedded Winsock2 HTTP/JSON Bridge:** Exposes `/state` and `/exec?cmd=...` on `127.0.0.1:8080` with CORS enabled, streaming live buffer pool frames, disk pages, WAL entries, and step-by-step trace events to the React frontend.

---

## Project Structure

```text
glassboxdb-c-react-demo/
├── engine/
│   └── main.cpp                    # Unified C++20 storage engine + Winsock2 HTTP server
├── ui/
│   ├── src/
│   │   ├── App.jsx                 # 5-panel interactive storage engine dashboard
│   │   └── BPlusTreeVisualizer.jsx # Interactive SVG B+ Tree & 4KB page byte inspector
│   └── package.json
├── start.bat                       # One-click Windows build & launch script
├── .gitignore
└── README.md
```
└── README.md

---

## Supported Commands

| Command | Syntax | Behavior |
| :--- | :--- | :--- |
| **Insert / Update** | `PUT <key> <value>` | Appends LSN to WAL, inserts or updates key in sorted leaf slot, and splits overflowing pages. |
| **Point Lookup** | `GET <key>` | Routes from root signpost down to target leaf and returns value (updating buffer pool hit/miss rate). |
| **Range Scan** | `SCAN <start> <end>` | Routes to `start` leaf and traverses horizontal `next_leaf` pointers (`P0 -> P1 -> ...`) until `end`. |
| **Delete** | `DELETE <key>` | Appends `DELETE` LSN to WAL, removes key from leaf page, and compacts trailing slots. |
| **Checkpoint** | `CHECKPOINT` | Flushes all `DIRTY` RAM frames to `glassbox.db`, marks them `CLEAN`, and records checkpoint LSN. |
| **Power Cut** | `CRASH` | Simulates sudden power loss by wiping all 4 volatile RAM frames without flushing dirty pages. |
| **Crash Recovery** | `RECOVER` | Replays `glassbox.wal` sequentially from LSN 1 to deterministically rebuild the B+ Tree on disk. |
| **Reset** | `RESET` | Truncates `glassbox.db`, clears `glassbox.wal`, and resets the buffer pool to a fresh root page. |

---

## Quick Start (Windows)

### Prerequisites
* **C++20 Compiler:** MinGW-w64 GCC (`g++` with `-std=c++20` and Winsock2 `-lws2_32`)
* **Node.js (v18+)** & `npm`

### Option A: One-Click Launch
Double-click **`start.bat`** (or run `start.bat` from Command Prompt) in the repository root to compile `engine/main.cpp` and launch both the C++ engine (`:8080`) and React visualizer (`:5173`).

### Option B: Manual Build & Run
1. **Compile and start the C++20 storage engine:**
   g++ -std=c++20 -O2 engine\main.cpp -o engine\db_live.exe -lws2_32
   engine\db_live.exe
2. **Start the React + Vite frontend (in a second terminal):**
   cd ui
   npm install
   npm run dev
3. Open **`http://localhost:5173`** in your browser.

---

## Demo Walkthrough

1. **Fill a Leaf Page:** Run `PUT 10 Monitor`, `PUT 20 Keyboard`, and `PUT 30 CPU` to fill all 3 slots of `Page P0` (marked `DIRTY` in RAM).
2. **Trigger a Live B+ Tree Split:** Run `PUT 40 Mouse`. Watch `Page P0` split into `P0` and `P1`, promoting routing key `30` into a new internal root **`Page P2`**.
3. **Run a Linked-Leaf Range Scan:** Run `SCAN 15 50` (or use the range inputs) and observe `LEAF_SCAN` -> `LEAF_HOP` across `next_leaf` pointers in the Causal Execution Trace.
4. **Simulate a Power Cut & Recover:** Click **Pull the plug (CRASH)** to wipe volatile RAM frames, then click **Recover from WAL** to watch `glassbox.wal` replay every LSN and reconstruct the exact B+ Tree.