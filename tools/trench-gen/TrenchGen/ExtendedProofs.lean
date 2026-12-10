import Std.Tactic.BVDecide
import TrenchGen.ExtendedSpec

namespace TrenchGen.ExtendedProofs

open TrenchGen.ExtendedSpec

theorem e1_clamp24_in_bounds :
    ∀ (v : BitVec 64), inQ10Bounds32 (clamp24_i64 v) = true := by
  intro v
  simp only [inQ10Bounds32, clamp24_i64, q10Min64, q10Max64, q10Min32, q10Max32]
  bv_decide

theorem e2_clamp24_idempotent :
    ∀ (v : BitVec 64), clamp24_i64 ((clamp24_i64 v).signExtend 64) = clamp24_i64 v := by
  intro v
  simp only [clamp24_i64, q10Min64, q10Max64, q10Min32, q10Max32]
  bv_decide

theorem e3_integrate_zero_vel :
    ∀ (pos dt : BitVec 32), inQ10Bounds32 pos = true → integrateStepQ10 pos 0#32 dt = pos := by
  intro pos dt hpos
  simp only [inQ10Bounds32, integrateStepQ10, sdiv1024, clamp24_i64,
             q10Min64, q10Max64, q10Min32, q10Max32] at hpos ⊢
  bv_decide

theorem e4_integrate_in_bounds :
    ∀ (pos vel dt : BitVec 32), inQ10Bounds32 (integrateStepQ10 pos vel dt) = true := by
  intro pos vel dt
  exact e1_clamp24_in_bounds _

theorem e5_propagate_in_bounds :
    ∀ (pw cl : BitVec 32),
      inWorld8Bounds32 pw = true → inQ10Bounds32 cl = true →
      propagateWorldQ10 pw cl = pw + cl ∧ inWorld9Bounds32 (propagateWorldQ10 pw cl) = true := by
  intro pw cl hpw hcl
  simp only [inWorld8Bounds32, inWorld9Bounds32, inQ10Bounds32, propagateWorldQ10,
             q10Min32, q10Max32, i32Min64, i32Max64, i32Min32, i32Max32] at hpw hcl ⊢
  constructor <;> bv_decide

theorem e6_wrap_irrefl :
    ∀ (t : BitVec 32), wrapAfter32 t t = false := by
  intro t
  simp only [wrapAfter32]
  bv_decide

theorem e7_wrap_asymm :
    ∀ (a b : BitVec 32), wrapAfter32 a b = true → wrapAfter32 b a = false := by
  intro a b h
  simp only [wrapAfter32] at h ⊢
  bv_decide

theorem e8_wrap_step_one :
    ∀ (t : BitVec 32), wrapAfter32 (t + 1#32) t = true := by
  intro t
  simp only [wrapAfter32]
  bv_decide

theorem e9_wrap_quarter_trans :
    ∀ (a b c : BitVec 32),
      wrapStepQuarter a b = true → wrapStepQuarter b c = true → wrapAfter32 c a = true := by
  intro a b c hab hbc
  simp only [wrapStepQuarter, wrapAfter32] at hab hbc ⊢
  bv_decide

theorem e10_chunk_mask_complete :
    ∀ (count idx : BitVec 8) (received : BitVec 64),
      0#8 < count → count <= 64#8 →
      (count == 64#8 || (received >>> count.zeroExtend 64) == 0#64) = true →
      idx < count →
      (received == chunkWantMask count → chunkBitSet received idx = true) := by
  intro count idx received hc0 hc64 htop hidx hrec
  simp only [chunkWantMask, chunkBitSet] at hrec ⊢
  bv_decide

theorem e10b_chunk_mask_missing_rejects :
    ∀ (count idx : BitVec 8) (received : BitVec 64),
      0#8 < count → count <= 64#8 → idx < count →
      chunkBitSet received idx = false →
      (received == chunkWantMask count) = false := by
  intro count idx received hc0 hc64 hidx hmiss
  simp only [chunkWantMask, chunkBitSet] at hmiss ⊢
  bv_decide

theorem e11_chunk_write_bounds :
    ∀ (index count len : BitVec 16),
      count <= 64#16 → index < count → len <= 1300#16 →
      chunkWriteEnd index len <= 83200#32 := by
  intro index count len hc hi hl
  simp only [chunkWriteEnd]
  bv_decide

theorem e12_iso_sightline_screen_invariant :
    ∀ (u v h : BitVec 32),
      isoScreenX (u + 2#32) (v + 3#32) = isoScreenX u v ∧
      isoScreenY (u + 2#32) (v + 3#32) (h + 96#32) = isoScreenY u v h := by
  intro u v h
  simp only [isoScreenX, isoScreenY]
  constructor <;> grind

theorem e13_iso_sightline_depth_monotone :
    ∀ (u v h : BitVec 32),
      isoDepthScalar (u + 2#32) (v + 3#32) (h + 96#32) = isoDepthScalar u v h + 192#32 := by
  intro u v h
  simp only [isoDepthScalar]
  bv_decide

theorem e14_iso_uv_inverse_exact :
    ∀ (u v : BitVec 32),
      isoUnprojNumerU (isoScreenX u v) (isoScreenY u v 0#32) = (BitVec.ofInt 32 1536) * u ∧
      isoUnprojNumerV (isoScreenX u v) (isoScreenY u v 0#32) = (BitVec.ofInt 32 1536) * v := by
  intro u v
  simp only [isoUnprojNumerU, isoUnprojNumerV, isoScreenX, isoScreenY]
  constructor <;> grind

theorem e15_bsearch_mid_bounds :
    ∀ (lo hi : BitVec 32),
      lo < hi → lo <= bsearchMid32 lo hi ∧ bsearchMid32 lo hi < hi := by
  intro lo hi h
  simp only [bsearchMid32]
  constructor <;> bv_decide

theorem e16_clip_intersect_exact :
    ∀ (p a0 a1 b0 b1 : BitVec 32),
      (!a1.slt a0) = true → (!b1.slt b0) = true →
      inSpan32 p (intersectLo32 a0 b0) (intersectHi32 a0 a1 b0 b1) =
        (inSpan32 p a0 a1 && inSpan32 p b0 b1) := by
  intro p a0 a1 b0 b1 ha hb
  simp only [inSpan32, intersectLo32, intersectHi32, maxI32, minI32]
  bv_decide

theorem e17_box_beats_strict_order :
    ∀ (z1 z2 z3 : BitVec 16) (o1 o2 o3 : BitVec 32),
      boxBeats z1 z1 o1 o1 = false ∧
      (boxBeats z1 z2 o1 o2 = true → boxBeats z2 z1 o2 o1 = false) ∧
      (boxBeats z1 z2 o1 o2 = true → boxBeats z2 z3 o2 o3 = true → boxBeats z1 z3 o1 o3 = true) := by
  intro z1 z2 z3 o1 o2 o3
  simp only [boxBeats]
  refine ⟨?_, ?_, ?_⟩
  · bv_decide
  · intro h
    bv_decide
  · intro h12 h23
    bv_decide

theorem e18_lazy_bw_window_bounded :
    ∀ (bitPos bits : BitVec 32),
      bitPos <= (83200#32 * 8#32) → 1#32 <= bits → bits <= 64#32 →
      bwFirstByte bitPos < bwEndByteExcl bitPos bits ∧
      bwEndByteExcl bitPos bits - bwFirstByte bitPos <= 9#32 := by
  intro bitPos bits hp h1 h64
  simp only [bwFirstByte, bwEndByteExcl]
  constructor <;> bv_decide

theorem allExtendedInvariantsHold : TrenchGen.ExtendedSpec.ExtendedEngineInvariants :=
  { e1_clamp24_in_bounds := e1_clamp24_in_bounds
    e2_clamp24_idempotent := e2_clamp24_idempotent
    e3_integrate_zero_vel := e3_integrate_zero_vel
    e4_integrate_in_bounds := e4_integrate_in_bounds
    e5_propagate_in_bounds := e5_propagate_in_bounds
    e6_wrap_irrefl := e6_wrap_irrefl
    e7_wrap_asymm := e7_wrap_asymm
    e8_wrap_step_one := e8_wrap_step_one
    e9_wrap_quarter_trans := e9_wrap_quarter_trans
    e10_chunk_mask_complete := e10_chunk_mask_complete
    e10b_chunk_mask_missing_rejects := e10b_chunk_mask_missing_rejects
    e11_chunk_write_bounds := e11_chunk_write_bounds
    e12_iso_sightline_screen_invariant := e12_iso_sightline_screen_invariant
    e13_iso_sightline_depth_monotone := e13_iso_sightline_depth_monotone
    e14_iso_uv_inverse_exact := e14_iso_uv_inverse_exact
    e15_bsearch_mid_bounds := e15_bsearch_mid_bounds
    e16_clip_intersect_exact := e16_clip_intersect_exact
    e17_box_beats_strict_order := e17_box_beats_strict_order
    e18_lazy_bw_window_bounded := e18_lazy_bw_window_bounded }

end TrenchGen.ExtendedProofs

#print axioms TrenchGen.ExtendedProofs.allExtendedInvariantsHold
