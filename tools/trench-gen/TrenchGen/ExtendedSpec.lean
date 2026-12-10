/-
  TrenchGen.ExtendedSpec — Locked Formal Specification for Extended Engine Invariants.
  DO NOT MODIFY THIS FILE WHEN PROVING.
  All theorem obligations in `ExtendedEngineInvariants` must be discharged in
  `TrenchGen/ExtendedProofs.lean` without `sorry`, `admit`, `native_decide`, or custom `axiom`s.
-/

namespace TrenchGen.ExtendedSpec

/-! ## 1. Q10 Saturating 64-Bit Velocity Integration & World Propagation (`core/mealy_tick.c`) -/

def q10Min64 : BitVec 64 := BitVec.ofInt 64 (-8388608)
def q10Max64 : BitVec 64 := BitVec.ofInt 64 8388607
def q10Min32 : BitVec 32 := BitVec.ofInt 32 (-8388608)
def q10Max32 : BitVec 32 := BitVec.ofInt 32 8388607

def clamp24_i64 (v : BitVec 64) : BitVec 32 :=
  if v.slt q10Min64 then q10Min32
  else if q10Max64.slt v then q10Max32
  else v.truncate 32

def inQ10Bounds32 (v : BitVec 32) : Bool :=
  (!v.slt q10Min32) && (!q10Max32.slt v)

/-- Signed truncating division by 1024 (`prod / 1024` in C99). -/
def sdiv1024 (prod : BitVec 64) : BitVec 64 :=
  if prod.slt 0#64 then
    -((-prod) >>> 10)
  else
    prod >>> 10

def integrateStepQ10 (pos vel dt_q10 : BitVec 32) : BitVec 32 :=
  let prod : BitVec 64 := vel.signExtend 64 * dt_q10.zeroExtend 64
  let delta : BitVec 64 := sdiv1024 prod
  clamp24_i64 (pos.signExtend 64 + delta)

def i32Min64 : BitVec 64 := BitVec.ofInt 64 (-2147483648)
def i32Max64 : BitVec 64 := BitVec.ofInt 64 2147483647
def i32Min32 : BitVec 32 := BitVec.ofInt 32 (-2147483648)
def i32Max32 : BitVec 32 := BitVec.ofInt 32 2147483647

/-- Exact mirror of `trench_sat_add_i32` used in `rebuild_hierarchy_and_propagate` (`core/mealy_tick.c`). -/
def propagateWorldQ10 (parentWorld childLocal : BitVec 32) : BitVec 32 :=
  let sum : BitVec 64 := parentWorld.signExtend 64 + childLocal.signExtend 64
  if sum.slt i32Min64 then i32Min32
  else if i32Max64.slt sum then i32Max32
  else sum.truncate 32

/-- 8-deep accumulated parent world bounds `[-8 * 8388608, +8 * 8388607]`. -/
def inWorld8Bounds32 (v : BitVec 32) : Bool :=
  (!v.slt (BitVec.ofInt 32 (-67108864))) && (!(BitVec.ofInt 32 67108856).slt v)

/-- 9-deep accumulated world bounds `[-9 * 8388608, +9 * 8388607]` (strictly within `int32_t`). -/
def inWorld9Bounds32 (v : BitVec 32) : Bool :=
  (!v.slt (BitVec.ofInt 32 (-75497472))) && (!(BitVec.ofInt 32 75497463).slt v)

/-! ## 2. Wrap-Safe 32-Bit Modular Tick & Sequence Ordering (`core/mealy_net.c`, `core/net_clock.c`) -/

/-- Exact mirror of `(int32_t)(a - b) > 0` in C99. -/
def wrapAfter32 (a b : BitVec 32) : Bool :=
  (0#32).slt (a - b)

/-- Quarter-space positive step `(0 < (int32_t)(b - a) <= 0x3FFFFFFF)`. -/
def wrapStepQuarter (a b : BitVec 32) : Bool :=
  let d := b - a
  (0#32).slt d && !(0x3FFFFFFF#32).slt d

/-! ## 3. `MealyNet` 64-Chunk u64 Bitmask Reassembly & Buffer Bounds (`core/mealy_net.c`) -/

def chunkWantMask (count : BitVec 8) : BitVec 64 :=
  if count == 64#8 then ~~~0#64
  else (1#64 <<< count.zeroExtend 64) - 1#64

def chunkBitSet (mask : BitVec 64) (idx : BitVec 8) : Bool :=
  ((mask >>> idx.zeroExtend 64) &&& 1#64) == 1#64

def chunkWriteEnd (index len : BitVec 16) : BitVec 32 :=
  index.zeroExtend 32 * 1300#32 + len.zeroExtend 32

/-! ## 4. 2.5D Isometric Trimetric Sightline Nullspace & Exact UV Inverse (`core/iso_map.c`) -/

def isoScreenX (u v : BitVec 32) : BitVec 32 :=
  (BitVec.ofInt 32 (-48)) * u + (BitVec.ofInt 32 32) * v

def isoScreenY (u v h : BitVec 32) : BitVec 32 :=
  (BitVec.ofInt 32 12) * u + (BitVec.ofInt 32 24) * v - h

def isoDepthScalar (u v h : BitVec 32) : BitVec 32 :=
  (BitVec.ofInt 32 12) * u + (BitVec.ofInt 32 24) * v + h

def isoUnprojNumerU (sx sy : BitVec 32) : BitVec 32 :=
  (BitVec.ofInt 32 (-24)) * sx + (BitVec.ofInt 32 32) * sy

def isoUnprojNumerV (sx sy : BitVec 32) : BitVec 32 :=
  (BitVec.ofInt 32 12) * sx + (BitVec.ofInt 32 48) * sy

/-! ## 5. Overflow-Free Binary Search, Scissor Clip Intersection, & Reverse-Z Total Order -/

def bsearchMid32 (lo hi : BitVec 32) : BitVec 32 :=
  lo + ((hi - lo) >>> 1)

def maxI32 (a b : BitVec 32) : BitVec 32 :=
  if b.slt a then a else b

def minI32 (a b : BitVec 32) : BitVec 32 :=
  if a.slt b then a else b

/-- 1D half-open interval `[x0, x1)` containment (`x0 <= p < x1`). -/
def inSpan32 (p x0 x1 : BitVec 32) : Bool :=
  (!p.slt x0) && p.slt x1

def intersectLo32 (a0 b0 : BitVec 32) : BitVec 32 :=
  maxI32 a0 b0

def intersectHi32 (a0 a1 b0 b1 : BitVec 32) : BitVec 32 :=
  let lo := maxI32 a0 b0
  let hi := minI32 a1 b1
  maxI32 lo hi

/-- Reverse-Z hit priority (`core/canvas.c`): higher `zLayer` wins; ties broken by higher `order`. -/
def boxBeats (zCand zBest : BitVec 16) (ordCand ordBest : BitVec 32) : Bool :=
  if zBest.slt zCand then true
  else if zCand == zBest then ordBest < ordCand
  else false

/-! ## 6. Lazy BitWriter Byte-Touch Bound (`trench_bw_put_bits` optimization) -/

def bwFirstByte (bitPos : BitVec 32) : BitVec 32 :=
  bitPos >>> 3

def bwEndByteExcl (bitPos bits : BitVec 32) : BitVec 32 :=
  (bitPos + bits + 7#32) >>> 3

/-! ## 7. Master Extended Proof Obligations -/

structure ExtendedEngineInvariants : Prop where
  e1_clamp24_in_bounds :
    ∀ (v : BitVec 64), inQ10Bounds32 (clamp24_i64 v) = true
  e2_clamp24_idempotent :
    ∀ (v : BitVec 64), clamp24_i64 ((clamp24_i64 v).signExtend 64) = clamp24_i64 v
  e3_integrate_zero_vel :
    ∀ (pos dt : BitVec 32), inQ10Bounds32 pos = true → integrateStepQ10 pos 0#32 dt = pos
  e4_integrate_in_bounds :
    ∀ (pos vel dt : BitVec 32), inQ10Bounds32 (integrateStepQ10 pos vel dt) = true
  e5_propagate_in_bounds :
    ∀ (pw cl : BitVec 32),
      inWorld8Bounds32 pw = true → inQ10Bounds32 cl = true →
      propagateWorldQ10 pw cl = pw + cl ∧ inWorld9Bounds32 (propagateWorldQ10 pw cl) = true
  e6_wrap_irrefl :
    ∀ (t : BitVec 32), wrapAfter32 t t = false
  e7_wrap_asymm :
    ∀ (a b : BitVec 32), wrapAfter32 a b = true → wrapAfter32 b a = false
  e8_wrap_step_one :
    ∀ (t : BitVec 32), wrapAfter32 (t + 1#32) t = true
  e9_wrap_quarter_trans :
    ∀ (a b c : BitVec 32),
      wrapStepQuarter a b = true → wrapStepQuarter b c = true → wrapAfter32 c a = true
  e10_chunk_mask_complete :
    ∀ (count idx : BitVec 8) (received : BitVec 64),
      0#8 < count → count <= 64#8 →
      (count == 64#8 || (received >>> count.zeroExtend 64) == 0#64) = true →
      idx < count →
      (received == chunkWantMask count → chunkBitSet received idx = true)
  e10b_chunk_mask_missing_rejects :
    ∀ (count idx : BitVec 8) (received : BitVec 64),
      0#8 < count → count <= 64#8 → idx < count →
      chunkBitSet received idx = false →
      (received == chunkWantMask count) = false
  e11_chunk_write_bounds :
    ∀ (index count len : BitVec 16),
      count <= 64#16 → index < count → len <= 1300#16 →
      chunkWriteEnd index len <= 83200#32
  e12_iso_sightline_screen_invariant :
    ∀ (u v h : BitVec 32),
      isoScreenX (u + 2#32) (v + 3#32) = isoScreenX u v ∧
      isoScreenY (u + 2#32) (v + 3#32) (h + 96#32) = isoScreenY u v h
  e13_iso_sightline_depth_monotone :
    ∀ (u v h : BitVec 32),
      isoDepthScalar (u + 2#32) (v + 3#32) (h + 96#32) = isoDepthScalar u v h + 192#32
  e14_iso_uv_inverse_exact :
    ∀ (u v : BitVec 32),
      isoUnprojNumerU (isoScreenX u v) (isoScreenY u v 0#32) = (BitVec.ofInt 32 1536) * u ∧
      isoUnprojNumerV (isoScreenX u v) (isoScreenY u v 0#32) = (BitVec.ofInt 32 1536) * v
  e15_bsearch_mid_bounds :
    ∀ (lo hi : BitVec 32),
      lo < hi → lo <= bsearchMid32 lo hi ∧ bsearchMid32 lo hi < hi
  e16_clip_intersect_exact :
    ∀ (p a0 a1 b0 b1 : BitVec 32),
      (!a1.slt a0) = true → (!b1.slt b0) = true →
      inSpan32 p (intersectLo32 a0 b0) (intersectHi32 a0 a1 b0 b1) =
        (inSpan32 p a0 a1 && inSpan32 p b0 b1)
  e17_box_beats_strict_order :
    ∀ (z1 z2 z3 : BitVec 16) (o1 o2 o3 : BitVec 32),
      boxBeats z1 z1 o1 o1 = false ∧
      (boxBeats z1 z2 o1 o2 = true → boxBeats z2 z1 o2 o1 = false) ∧
      (boxBeats z1 z2 o1 o2 = true → boxBeats z2 z3 o2 o3 = true → boxBeats z1 z3 o1 o3 = true)
  e18_lazy_bw_window_bounded :
    ∀ (bitPos bits : BitVec 32),
      bitPos <= (83200#32 * 8#32) → 1#32 <= bits → bits <= 64#32 →
      bwFirstByte bitPos < bwEndByteExcl bitPos bits ∧
      bwEndByteExcl bitPos bits - bwFirstByte bitPos <= 9#32

end TrenchGen.ExtendedSpec
