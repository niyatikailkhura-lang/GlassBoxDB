import { useEffect, useState } from "react";
import BPlusTreeVisualizer from "./BPlusTreeVisualizer";
const ENGINE_URL = "http://127.0.0.1:8080";

export default function App() {
  const [db, setDb] = useState(null);
  const [cmd, setCmd] = useState("PUT 20 Monitor");
  const [scanStart, setScanStart] = useState("15");
  const [scanEnd, setScanEnd] = useState("50");
  const [connected, setConnected] = useState(false);
  const [error, setError] = useState("");

  // 1. Fetch initial snapshot from C++ engine on load
  async function fetchState() {
    try {
      const res = await fetch(`${ENGINE_URL}/state`);
      const data = await res.json();
      setDb(data);
      setConnected(true);
      setError("");
    } catch {
      setConnected(false);
      setError("Cannot reach C++ engine on http://127.0.0.1:8080. Make sure engine\\server.exe is running.");
    }
  }

  // 2. Send any command (PUT, GET, CRASH, RECOVER, RESET) to C++ engine
  async function runCommand(commandText) {
    if (!commandText.trim()) return;
    try {
      const res = await fetch(`${ENGINE_URL}/exec?cmd=${encodeURIComponent(commandText.trim())}`);
      const data = await res.json();
      setDb(data);
      setConnected(true);
      setError("");
    } catch {
      setConnected(false);
      setError("Lost connection to C++ engine on http://127.0.0.1:8080.");
    }
  }

  useEffect(() => {
    fetchState();
  }, []);

  const totalLookups = db ? db.hits + db.misses : 0;
  const hitRate = totalLookups > 0 ? Math.round((db.hits / totalLookups) * 100) : 0;

  return (
    <div style={styles.page}>
      {/* HEADER BAR */}
      <header style={styles.header}>
        <div>
          <h1 style={styles.title}>GlassBox DB <span style={styles.badge}>C++20 Storage Engine</span></h1>
          <p style={styles.subtitle}>4KB Pages · 4-Slot LRU Buffer Pool · Order-4 B+ Tree · Write-Ahead Log</p>
        </div>
        <div style={styles.statusBox}>
          <span style={{ ...styles.dot, background: connected ? "#22c55e" : "#ef4444" }} />
          <span>{connected ? "Connected to 127.0.0.1:8080" : "Disconnected"}</span>
          <button onClick={fetchState} style={styles.secondaryBtn}>Refresh</button>
        </div>
      </header>

      {error && <div style={styles.errorBanner}>{error}</div>}

      {/* PANEL 1: COMMAND CONSOLE & CRASH CONTROLS */}
      <section style={styles.card}>
        <div style={styles.rowBetween}>
          <h2 style={styles.cardTitle}>1. Command Console & Crash Simulation</h2>
          <div style={styles.btnGroup}>
            <button onClick={() => runCommand("PUT 30 Keyboard")} style={styles.chipBtn}>+ PUT 30 Keyboard</button>
            <button onClick={() => runCommand("PUT 40 Mouse")} style={styles.chipBtn}>+ PUT 40 Mouse (Split!)</button>

            <div style={{ display: "flex", alignItems: "center", gap: "4px", background: "#0f172a", padding: "3px 6px", borderRadius: "6px", border: "1px solid #334155" }}>
              <input
                type="number"
                value={scanStart}
                onChange={(e) => setScanStart(e.target.value)}
                style={{ width: "52px", background: "#1e293b", color: "#f8fafc", border: "1px solid #475569", borderRadius: "4px", padding: "3px 6px", fontSize: "12px" }}
                placeholder="Start"
              />
              <span style={{ color: "#94a3b8", fontSize: "12px" }}>to</span>
              <input
                type="number"
                value={scanEnd}
                onChange={(e) => setScanEnd(e.target.value)}
                style={{ width: "52px", background: "#1e293b", color: "#f8fafc", border: "1px solid #475569", borderRadius: "4px", padding: "3px 6px", fontSize: "12px" }}
                placeholder="End"
              />
              <button
                type="button"
                onClick={() => runCommand(`SCAN ${scanStart} ${scanEnd}`)}
                style={styles.chipBtn}
              >
                Scan Range
              </button>
            </div>

            <button onClick={() => runCommand("CHECKPOINT")} style={styles.chipBtn}>Checkpoint (Flush)</button>
            <button onClick={() => runCommand("CRASH")} style={styles.dangerBtn}>Pull the plug (CRASH)</button>
            <button onClick={() => runCommand("RECOVER")} style={styles.successBtn}>Recover from WAL</button>
            <button onClick={() => runCommand("RESET")} style={styles.secondaryBtn}>Reset DB</button>
          </div>
        </div>

        <form
          onSubmit={(e) => {
            e.preventDefault();
            runCommand(cmd);
          }}
          style={styles.form}
        >
          <input
            value={cmd}
            onChange={(e) => setCmd(e.target.value)}
            placeholder="e.g. PUT 50 GPU  or  GET 20"
            style={styles.input}
          />
          <button type="submit" style={styles.primaryBtn}>Run Command</button>
        </form>

        {db && (
          <div style={styles.statusLine}>
            <strong>Engine Response:</strong> <code>{db.status}</code>
          </div>
        )}
      </section>

      {db && (
        <div style={styles.grid}>
          {/* PANEL 2: 4-FRAME RAM BUFFER POOL */}
          <section style={styles.card}>
            <div style={styles.rowBetween}>
              <h2 style={styles.cardTitle}>2. RAM Buffer Pool (4 Frames · LRU)</h2>
              <span style={styles.meta}>
                Hits: <strong>{db.hits}</strong> · Misses: <strong>{db.misses}</strong> ({hitRate}% hit rate)
              </span>
            </div>
            <div style={styles.frameGrid}>
              {db.bufferPool.map((frame) => (
                <div
                  key={frame.slot}
                  style={{
                    ...styles.frameBox,
                    borderColor: frame.pageId === null ? "#334155" : frame.dirty ? "#f59e0b" : "#38bdf8",
                  }}
                >
                  <div style={styles.rowBetween}>
                    <strong>Slot {frame.slot}</strong>
                    {frame.pageId !== null && (
                      <span style={{ ...styles.pill, background: frame.dirty ? "#78350f" : "#0c4a6e" }}>
                        {frame.dirty ? "DIRTY (RAM only)" : "CLEAN"}
                      </span>
                    )}
                  </div>
                  <div style={styles.frameMain}>
                    {frame.pageId === null ? "EMPTY" : `Page P${frame.pageId}`}
                  </div>
                  <div style={styles.meta}>
                    Pin: {frame.pinCount} · LRU Clock: {frame.lastUsed}
                  </div>
                </div>
              ))}
            </div>
          </section>

          {/* PANEL 3: CAUSAL EXECUTION TRACE */}
          <section style={styles.card}>
            <h2 style={styles.cardTitle}>3. Causal Execution Trace (Last Operation)</h2>
            {db.trace.length === 0 ? (
              <p style={styles.meta}>Run a command to see internal engine events step-by-step.</p>
            ) : (
              <ol style={styles.traceList}>
                {db.trace.map((ev, i) => (
                  <li key={i} style={styles.traceItem}>
                    <span style={styles.traceTag}>{ev.type}</span>
                    <span>{ev.detail}</span>
                  </li>
                ))}
              </ol>
            )}
          </section>

          {/* PANEL 4: ORDER-4 B+ TREE & 4KB PAGES */}
       <section style={{ ...styles.card, gridColumn: "1 / -1" }}>
         <div style={styles.rowBetween}>
           <h2 style={styles.cardTitle}>4. B+ Tree Visualizer & 4,096-Byte Disk Pages</h2>
           <span style={styles.meta}>Root Page: <strong>P{db.rootPageId}</strong></span>
         </div>
         <BPlusTreeVisualizer
           pages={db.pages}
           rootPageId={db.rootPageId}
           trace={db.trace}
           bufferPool={db.bufferPool}
           onDeleteKey={(k) => runCommand(`DELETE ${k}`)}
         />
       </section>

          {/* PANEL 5: WRITE-AHEAD LOG (WAL) */}
          <section style={styles.card}>
            <div style={styles.rowBetween}>
              <h2 style={styles.cardTitle}>5. Write-Ahead Log (glassbox.wal)</h2>
              <span style={styles.meta}>WAL Frontier: <strong>LSN {db.walLsn}</strong></span>
            </div>
            {db.wal.length === 0 ? (
              <p style={styles.meta}>WAL is empty. Every PUT writes a durability receipt here first.</p>
            ) : (
              <div style={styles.walBox}>
                {db.wal.map((rec) => (
                  <div key={rec.lsn} style={styles.walLine}>
                    <span style={styles.lsnBadge}>LSN {rec.lsn}</span>
                    <code>{rec.op} {rec.key} "{rec.value}"</code>
                  </div>
                ))}
              </div>
            )}
          </section>
        </div>
      )}
    </div>
  );
}

const styles = {
  page: { fontFamily: "system-ui, sans-serif", background: "#0f172a", color: "#f8fafc", minHeight: "100vh", padding: "20px" },
  header: { display: "flex", justifyContent: "space-between", alignItems: "center", borderBottom: "1px solid #1e293b", paddingBottom: "14px", marginBottom: "18px", flexWrap: "wrap", gap: "12px" },
  title: { margin: 0, fontSize: "22px", display: "flex", alignItems: "center", gap: "10px" },
  badge: { fontSize: "12px", background: "#1e293b", color: "#38bdf8", padding: "3px 8px", borderRadius: "6px" },
  subtitle: { margin: "4px 0 0", color: "#94a3b8", fontSize: "13px" },
  statusBox: { display: "flex", alignItems: "center", gap: "8px", background: "#1e293b", padding: "8px 12px", borderRadius: "8px", fontSize: "13px" },
  dot: { width: "10px", height: "10px", borderRadius: "50%" },
  errorBanner: { background: "#7f1d1d", border: "1px solid #ef4444", padding: "10px 14px", borderRadius: "8px", marginBottom: "16px", fontSize: "14px" },
  card: { background: "#1e293b", border: "1px solid #334155", borderRadius: "10px", padding: "16px", marginBottom: "16px" },
  cardTitle: { margin: "0 0 12px", fontSize: "16px", color: "#e2e8f0" },
  rowBetween: { display: "flex", justifyContent: "space-between", alignItems: "center", gap: "10px", flexWrap: "wrap", marginBottom: "10px" },
  btnGroup: { display: "flex", gap: "8px", flexWrap: "wrap" },
  form: { display: "flex", gap: "10px", marginBottom: "10px" },
  input: { flex: 1, padding: "10px 12px", borderRadius: "6px", border: "1px solid #475569", background: "#0f172a", color: "#fff", fontSize: "14px" },
  primaryBtn: { background: "#2563eb", color: "#fff", border: "none", padding: "10px 16px", borderRadius: "6px", cursor: "pointer", fontWeight: 600 },
  secondaryBtn: { background: "#334155", color: "#f8fafc", border: "none", padding: "6px 12px", borderRadius: "6px", cursor: "pointer", fontSize: "12px" },
  chipBtn: { background: "#0f172a", color: "#38bdf8", border: "1px solid #38bdf8", padding: "6px 10px", borderRadius: "6px", cursor: "pointer", fontSize: "12px" },
  dangerBtn: { background: "#991b1b", color: "#fecaca", border: "1px solid #ef4444", padding: "6px 10px", borderRadius: "6px", cursor: "pointer", fontSize: "12px", fontWeight: 600 },
  successBtn: { background: "#166534", color: "#bbf7d0", border: "1px solid #22c55e", padding: "6px 10px", borderRadius: "6px", cursor: "pointer", fontSize: "12px", fontWeight: 600 },
  statusLine: { background: "#0f172a", padding: "8px 12px", borderRadius: "6px", fontSize: "13px", color: "#cbd5e1" },
  grid: { display: "grid", gridTemplateColumns: "repeat(auto-fit, minmax(440px, 1fr))", gap: "16px" },
  frameGrid: { display: "grid", gridTemplateColumns: "repeat(2, 1fr)", gap: "10px" },
  frameBox: { background: "#0f172a", border: "2px solid #334155", borderRadius: "8px", padding: "10px" },
  frameMain: { fontSize: "18px", fontWeight: 700, margin: "6px 0" },
  pill: { fontSize: "11px", padding: "2px 6px", borderRadius: "4px", fontWeight: 600 },
  meta: { fontSize: "12px", color: "#94a3b8" },
  traceList: { margin: 0, paddingLeft: "18px", display: "flex", flexDirection: "column", gap: "8px" },
  traceItem: { fontSize: "13px", display: "flex", alignItems: "center", gap: "8px" },
  traceTag: { background: "#0f172a", color: "#38bdf8", border: "1px solid #334155", padding: "2px 6px", borderRadius: "4px", fontSize: "11px", fontWeight: 700 },
  pageList: { display: "flex", flexDirection: "column", gap: "10px" },
  pageCard: { background: "#0f172a", padding: "10px 12px", borderRadius: "6px" },
  slotRow: { display: "grid", gridTemplateColumns: "repeat(3, 1fr)", gap: "8px", marginTop: "8px" },
  slotCell: { background: "#1e293b", padding: "6px 8px", borderRadius: "4px", fontSize: "12px" },
  walBox: { background: "#0f172a", padding: "10px", borderRadius: "6px", maxHeight: "220px", overflowY: "auto", display: "flex", flexDirection: "column", gap: "6px" },
  walLine: { display: "flex", alignItems: "center", gap: "10px", fontSize: "13px" },
  lsnBadge: { background: "#1e293b", color: "#a855f7", padding: "2px 6px", borderRadius: "4px", fontSize: "11px", fontWeight: 700 },
};