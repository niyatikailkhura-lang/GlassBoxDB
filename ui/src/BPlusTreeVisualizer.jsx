import { useState } from "react";

export default function BPlusTreeVisualizer({ pages, rootPageId, trace, bufferPool, onDeleteKey }) {
  const [selectedPageId, setSelectedPageId] = useState(null);

  if (!pages || pages.length === 0) return null;

  const rootPage = pages.find((p) => p.pageId === rootPageId) || pages[0];
  const leafPages = pages.filter((p) => p.isLeaf);

  // Order leaves following the linked-list chain starting from root's leftmost child
  const orderedLeaves = [];
  const visited = new Set();
  let currId = rootPage.isLeaf ? rootPage.pageId : rootPage.children?.[0];

  while (currId !== undefined && currId !== -1 && !visited.has(currId)) {
    const found = leafPages.find((p) => p.pageId === currId);
    if (!found) break;
    orderedLeaves.push(found);
    visited.add(currId);
    currId = found.nextLeaf;
  }
  for (const lf of leafPages) {
    if (!visited.has(lf.pageId)) orderedLeaves.push(lf);
  }

  // Extract touched PageIds from the latest Causal Execution Trace
  const activePages = new Set();
  const splitPages = new Set();
  (trace || []).forEach((ev) => {
    const matches = ev.detail.match(/P(\d+)/g);
    if (matches) {
      matches.forEach((m) => {
        const id = Number(m.slice(1));
        activePages.add(id);
        if (ev.type === "PAGE_SPLIT" || ev.type === "NEW_ROOT") splitPages.add(id);
      });
    }
  });

  const dirtySet = new Set(
    (bufferPool || []).filter((f) => f.pageId !== null && f.dirty).map((f) => f.pageId)
  );

  // SVG Coordinate Geometry
  const leafCount = Math.max(orderedLeaves.length, 1);
  const cardW = 210;
  const gapX = 34;
  const svgW = Math.max(720, leafCount * cardW + (leafCount - 1) * gapX + 60);
  const hasInternalRoot = !rootPage.isLeaf;
  const svgH = hasInternalRoot ? 330 : 195;

  const rootW = 250;
  const rootX = (svgW - rootW) / 2;
  const rootY = 18;
  const rootH = 86;

  const leafY = hasInternalRoot ? 165 : 22;
  const leafH = 142;
  const totalLeavesW = leafCount * cardW + (leafCount - 1) * gapX;
  const startLeafX = (svgW - totalLeavesW) / 2;

  const leafPositions = {};
  orderedLeaves.forEach((lf, idx) => {
    leafPositions[lf.pageId] = {
      x: startLeafX + idx * (cardW + gapX),
      y: leafY,
    };
  });

  const inspectedPage = pages.find((p) => p.pageId === selectedPageId);

  return (
    <div style={vStyles.wrapper}>
      {/* TOP TELEMETRY BAR */}
      <div style={vStyles.topBar}>
        <div style={vStyles.legend}>
          <span style={vStyles.legendItem}>
            <span style={{ ...vStyles.swatch, background: "#38bdf8" }} /> Search / Scan Path
          </span>
          <span style={vStyles.legendItem}>
            <span style={{ ...vStyles.swatch, background: "#f59e0b" }} /> Split / Dirty in RAM
          </span>
          <span style={vStyles.legendItem}>
            <span style={{ ...vStyles.swatch, background: "#22c55e" }} /> Linked Leaf Chain
          </span>
        </div>
        <div style={vStyles.metaPill}>
          ORDER 4 · MAX 3 KEYS · {hasInternalRoot ? "2 LEVELS" : "1 LEVEL"} · {orderedLeaves.length} LEAVES
        </div>
      </div>

      {/* INTERACTIVE SVG TREE CANVAS */}
      <div style={vStyles.canvasScroll}>
        <svg width={svgW} height={svgH} style={{ display: "block", margin: "0 auto" }}>
          <defs>
            <marker id="arrow-active" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto">
              <path d="M0,1 L7,4 L0,7 Z" fill="#38bdf8" />
            </marker>
            <marker id="arrow-muted" markerWidth="8" markerHeight="8" refX="7" refY="4" orient="auto">
              <path d="M0,1 L7,4 L0,7 Z" fill="#475569" />
            </marker>
            <marker id="arrow-leaf" markerWidth="7" markerHeight="7" refX="6" refY="3.5" orient="auto">
              <path d="M0,1 L6,3.5 L0,6 Z" fill="#22c55e" />
            </marker>
          </defs>

          {/* PARENT -> CHILD POINTER ARROWS */}
          {hasInternalRoot &&
            rootPage.children.map((childId, idx) => {
              const childPos = leafPositions[childId];
              if (!childPos) return null;
              const slotCount = rootPage.children.length;
              const x1 = rootX + ((idx + 0.5) / slotCount) * rootW;
              const y1 = rootY + rootH;
              const x2 = childPos.x + cardW / 2;
              const y2 = childPos.y - 4;
              const isHighlighted = activePages.has(childId);

              return (
                <path
                  key={`edge-${childId}-${idx}`}
                  d={`M ${x1} ${y1} C ${x1} ${y1 + 36}, ${x2} ${y2 - 36}, ${x2} ${y2}`}
                  fill="none"
                  stroke={isHighlighted ? "#38bdf8" : "#475569"}
                  strokeWidth={isHighlighted ? 2.4 : 1.5}
                  strokeDasharray={isHighlighted ? "none" : "4 3"}
                  markerEnd={isHighlighted ? "url(#arrow-active)" : "url(#arrow-muted)"}
                />
              );
            })}

          {/* HORIZONTAL NEXT_LEAF CHAIN ARROWS */}
          {orderedLeaves.map((lf, idx) => {
            if (lf.nextLeaf === -1 || !leafPositions[lf.nextLeaf]) return null;
            const from = leafPositions[lf.pageId];
            const to = leafPositions[lf.nextLeaf];
            if (to.x <= from.x) return null;
            const x1 = from.x + cardW;
            const y1 = from.y + leafH / 2;
            const x2 = to.x - 4;
            const y2 = to.y + leafH / 2;
            const isHop =
              activePages.has(lf.pageId) && activePages.has(lf.nextLeaf) && idx < orderedLeaves.length - 1;

            return (
              <line
                key={`chain-${lf.pageId}-${lf.nextLeaf}`}
                x1={x1}
                y1={y1}
                x2={x2}
                y2={y2}
                stroke={isHop ? "#22c55e" : "#334155"}
                strokeWidth={isHop ? 2.4 : 1.6}
                strokeDasharray="5 4"
                markerEnd="url(#arrow-leaf)"
              />
            );
          })}

          {/* ROOT INTERNAL SIGNPOST NODE */}
          {hasInternalRoot && (
            <foreignObject x={rootX} y={rootY} width={rootW} height={rootH}>
              <div
                onClick={() => setSelectedPageId(rootPage.pageId)}
                style={{
                  ...vStyles.nodeCard,
                  borderColor: dirtySet.has(rootPage.pageId) ? "#f59e0b" : "#a855f7",
                  boxShadow: activePages.has(rootPage.pageId) ? "0 0 14px rgba(168,85,247,0.35)" : "none",
                }}
              >
                <div style={vStyles.nodeHeader}>
                  <span style={{ color: "#c084fc", fontWeight: 700 }}>P{rootPage.pageId} INTERNAL</span>
                  <span style={vStyles.rootTag}>★ ROOT</span>
                </div>
                <div style={vStyles.routingRow}>
                  {rootPage.keys.map((k, i) => (
                    <span key={i} style={vStyles.routingKey}>
                      {k}
                    </span>
                  ))}
                </div>
                <div style={vStyles.nodeFooter}>
                  Pointers: [{rootPage.children.map((c) => `P${c}`).join(" | ")}]
                </div>
              </div>
            </foreignObject>
          )}

          {/* LEAF PAGE NODES */}
          {orderedLeaves.map((lf) => {
            const pos = leafPositions[lf.pageId];
            const isDirty = dirtySet.has(lf.pageId);
            const isSplit = splitPages.has(lf.pageId);
            const isActive = activePages.has(lf.pageId);

            return (
              <foreignObject key={lf.pageId} x={pos.x} y={pos.y} width={cardW} height={leafH}>
                <div
                  onClick={() => setSelectedPageId(lf.pageId)}
                  style={{
                    ...vStyles.nodeCard,
                    borderColor: isSplit || isDirty ? "#f59e0b" : isActive ? "#38bdf8" : "#22c55e",
                    boxShadow: isActive ? "0 0 14px rgba(56,189,248,0.3)" : "none",
                  }}
                >
                  <div style={vStyles.nodeHeader}>
                    <span style={{ color: "#4ade80", fontWeight: 700 }}>
                      P{lf.pageId} LEAF {lf.pageId === rootPageId ? "★ ROOT" : ""}
                    </span>
                    <span style={{ fontSize: "10px", color: isDirty ? "#fbbf24" : "#94a3b8" }}>
                      {isDirty ? "● DIRTY" : `→ ${lf.nextLeaf === -1 ? "NULL" : `P${lf.nextLeaf}`}`}
                    </span>
                  </div>

                  <div style={vStyles.entriesCol}>
                    {[0, 1, 2].map((slotIdx) => {
                      const entry = lf.entries[slotIdx];
                      return (
                        <div key={slotIdx} style={entry ? vStyles.entryRow : vStyles.freeRow}>
                          {entry ? (
                            <>
                              <span>
                                <strong style={{ color: "#38bdf8" }}>{entry.key}</strong>{" "}
                                <span style={{ color: "#e2e8f0" }}>{entry.value}</span>
                              </span>
                              {onDeleteKey && (
                                <button
                                  type="button"
                                  onClick={(e) => {
                                    e.stopPropagation();
                                    onDeleteKey(entry.key);
                                  }}
                                  style={vStyles.delBtn}
                                  title={`Delete ${entry.key}`}
                                >
                                  ×
                                </button>
                              )}
                            </>
                          ) : (
                            <span>FREE SLOT (36B)</span>
                          )}
                        </div>
                      );
                    })}
                  </div>
                </div>
              </foreignObject>
            );
          })}
        </svg>
      </div>

      {/* CLICK-TO-INSPECT 4KB PAGE BYTES FOOTER */}
      <div style={vStyles.inspectorBar}>
        {inspectedPage ? (
          <span>
            <strong>Inspecting 4,096B Page P{inspectedPage.pageId}:</strong>{" "}
            {inspectedPage.isLeaf
              ? `LeafPage header (8B) + ${inspectedPage.entries.length}/3 LeafEntry slots (${
                  inspectedPage.entries.length * 36
                }B used, ${4088 - inspectedPage.entries.length * 36}B free) · next_leaf = ${
                  inspectedPage.nextLeaf === -1 ? "INVALID_PAGE_ID" : `P${inspectedPage.nextLeaf}`
                }`
              : `InternalPage header (4B) + ${inspectedPage.keys.length} routing keys [${inspectedPage.keys.join(
                  ", "
                )}] + ${inspectedPage.children.length} PageId pointers`}
          </span>
        ) : (
          <span>Tip: Click any tree node above to inspect its 4,096-byte C++ struct layout.</span>
        )}
      </div>
    </div>
  );
}

const vStyles = {
  wrapper: { display: "flex", flexDirection: "column", gap: "10px" },
  topBar: { display: "flex", justifyContent: "space-between", alignItems: "center", flexWrap: "wrap", gap: "8px" },
  legend: { display: "flex", gap: "14px", fontSize: "11px", color: "#94a3b8" },
  legendItem: { display: "flex", alignItems: "center", gap: "5px" },
  swatch: { width: "9px", height: "9px", borderRadius: "2px", display: "inline-block" },
  metaPill: { fontSize: "10px", background: "#0f172a", border: "1px solid #334155", color: "#94a3b8", padding: "3px 8px", borderRadius: "4px", letterSpacing: "0.4px" },
  canvasScroll: { background: "#090f1d", border: "1px solid #1e293b", borderRadius: "8px", overflowX: "auto", padding: "6px" },
  nodeCard: { background: "#111827", border: "1.5px solid #334155", borderRadius: "8px", padding: "8px 10px", height: "100%", boxSizing: "border-box", display: "flex", flexDirection: "column", justifyContent: "space-between", cursor: "pointer" },
  nodeHeader: { display: "flex", justifyContent: "space-between", alignItems: "center", fontSize: "11px", borderBottom: "1px solid #1e293b", paddingBottom: "4px" },
  rootTag: { background: "#3b0764", color: "#e9d5ff", padding: "1px 5px", borderRadius: "4px", fontSize: "10px", fontWeight: 700 },
  routingRow: { display: "flex", justifyContent: "center", gap: "8px", margin: "4px 0" },
  routingKey: { background: "#1e293b", border: "1px solid #475569", color: "#f8fafc", padding: "2px 10px", borderRadius: "4px", fontSize: "12px", fontWeight: 700 },
  nodeFooter: { fontSize: "10px", color: "#94a3b8", textAlign: "center" },
  entriesCol: { display: "flex", flexDirection: "column", gap: "4px", marginTop: "4px" },
  entryRow: { display: "flex", justifyContent: "space-between", alignItems: "center", background: "#1e293b", padding: "3px 7px", borderRadius: "4px", fontSize: "11px" },
  freeRow: { background: "#0f172a", border: "1px dashed #334155", color: "#64748b", padding: "3px 7px", borderRadius: "4px", fontSize: "10px", textAlign: "center" },
  delBtn: { background: "transparent", border: "none", color: "#f87171", cursor: "pointer", fontWeight: 700, fontSize: "13px", padding: "0 2px", lineHeight: 1 },
  inspectorBar: { background: "#0f172a", border: "1px solid #334155", borderRadius: "6px", padding: "7px 10px", fontSize: "12px", color: "#cbd5e1" },
};