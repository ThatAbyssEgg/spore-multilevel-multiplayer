#!/usr/bin/env python3
"""Extract Base -> GA function mappings for key Cell Stage functions from ga_map.json."""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_MAP = os.path.join(ROOT, "analysis", "images", "ga_map.json")

CELL_TARGETS = [
    # Lifecycle & Mode
    ("00e81cf0", "SP::cCellMode::Init"),
    ("00e81f30", "SP::cCellMode::Shutdown"),
    ("00e552f0", "SP::cCellMode::Activate"),
    ("00e7fc00", "SP::cCellMode::Deactivate"),
    ("00e80980", "SP::cCellMode::HandleSimulationUpdate"),
    ("00e806b0", "SP::sUpdate (CellSimulationUpdate)"),
    ("00e7f3a0", "SP::sUpdateGame"),
    ("00e7fd00", "SP::sLoadLevel"),
    ("00e5dba0", "SP::sInitGfx"),
    ("00e73f60", "SP::sUpdateGfx"),
    ("00e600a0", "CellCamera_Update"),
    ("00e6c9f0", "SP::sUpdateUI"),
    ("00e53b00", "CellUpdate_e53b00"),
    ("00e5b790", "CellUpdate_e5b790"),
    # Input
    ("00e6c860", "SP::cCellMode::OnMouseDown"),
    ("00e5c0f0", "SP::cCellMode::OnMouseUp"),
    ("00e51030", "SP::cCellMode::OnMouseMove"),
    ("00e7d660", "SP::cCellMode::OnMouseWheel"),
    ("00e818f0", "SP::cCellMode::OnKeyDown"),
    ("00e7ce10", "SP::cCellMode::OnKeyDown_Impl"),
    # Cell pool, creation, destruction, gfx
    ("00e74a20", "CreateCell (sCreateCell)"),
    ("00e4ef60", "SP_sDestroyCell"),
    ("00b721d0", "cSPObjectPoolT::GetSafe"),
    ("00b72210", "cSPObjectPoolT::Get"),
    ("00b72230", "cSPObjectPoolT::Next"),
    ("00b72260", "cSPObjectPoolT::Free"),
    ("00e31100", "cSPObjectPoolT::Begin"),
    ("00e6d340", "SP::CellUpdateAnimation"),
    ("00e66010", "ReleaseCellModel"),
    ("00e76af0", "SP::sCreateLeakAttachment"),
    ("00e76d70", "SP::sCreateCellAttachment"),
    # Simulation, AI, movement, fluid, blocks
    ("00e7a190", "MasterPerCellDispatch"),
    ("00e6f5b0", "CritterSync (AvatarCellUpdate)"),
    ("00e6eec0", "StepCell (CellMotionStep)"),
    ("00e7d370", "SP::sUpdateActiveBlocks"),
    ("00e59ee0", "SP::sUpdateFluidParticles"),
    ("00e68170", "UpdateFacingOrientation"),
    ("00e868f0", "SAP_RegisterCell"),
    ("00e86980", "SAP_UnregisterCell"),
    # Combat, eat, loot, abilities, death, messages
    ("00e7ba30", "cCellMessageDispatcher"),
    ("00e7a4a0", "CellDeathHandler"),
    ("00e7aee0", "CellBreakDeathEntry"),
    ("00e780a0", "CellKillCleanupDropLoot"),
    ("00e7d880", "SP::sEaten"),
    ("00e7dbd0", "SP::sOnEat"),
    ("00e7d760", "SP::sOnEatAI"),
    ("00e7b0a0", "AttachEatLeakInteraction"),
    ("00e771d0", "SP::sDropLoot"),
    ("00e72430", "AbilityActivateRecordBuild"),
    ("00e6b9b0", "SP::sUpdateElectricRibbonEffect"),
    ("00e80660", "SP::sDeathFromBeingEaten_End"),
    ("00e809a0", "CellMessageHandler_00e809a0"),
]


def main():
    map_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_MAP
    with open(map_path, "r", encoding="utf-8") as f:
        data = json.load(f)

    pairs = data["pairs"]
    print("Summary:", json.dumps(data["summary"], indent=2))
    print("\n{:<10} {:<10} {:<9} {:<6} {}".format("BaseVA", "GA_VA", "How", "Ratio", "Name"))
    print("-" * 78)
    missing = 0
    for bva, name in CELL_TARGETS:
        entry = pairs.get(bva)
        if entry is None:
            print(f"0x{bva} {'MISSING':<10} {'-':<9} {'-':<6} {name}")
            missing += 1
        else:
            gva = entry[0]
            how = entry[1]
            ratio = str(entry[2]) if len(entry) > 2 else "-"
            print(f"0x{bva} 0x{gva} {how:<9} {ratio:<6} {name}")

    # Also summarize SPCellGame manifest + nonmatching coverage
    spcell_dir = r"d:\DECOMPED_STUFF\spore-decomp\src\game\SPGonzago\SPCellGame"
    all_vas = set()
    for fname in ("manifest.txt", "nonmatching.txt", "partial.txt", "equivalent.txt"):
        p = os.path.join(spcell_dir, fname)
        if not os.path.exists(p):
            continue
        with open(p, "r", encoding="utf-8") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("#"):
                    continue
                parts = s.split()
                for tok in parts:
                    if len(tok) == 8 and all(c in "0123456789abcdefABCDEF" for c in tok):
                        all_vas.add(tok.lower())
                        break
    mapped = sum(1 for va in all_vas if va in pairs)
    identical = sum(1 for va in all_vas if va in pairs and pairs[va][1] in ("unique", "dup", "scan"))
    similar = sum(1 for va in all_vas if va in pairs and pairs[va][1] == "similar")
    print(f"\nSPCellGame tracked VAs: {len(all_vas)} total | {mapped} mapped ({identical} identical, {similar} similar, {len(all_vas) - mapped} unmapped)")
    print(f"Key targets missing: {missing}/{len(CELL_TARGETS)}")


if __name__ == "__main__":
    main()
