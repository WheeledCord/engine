import Std.Tactic.BVDecide
import TrenchGen.Spec

namespace TrenchGen.Proofs

open TrenchGen.Spec

theorem allEngineInvariantsHold : VerifiedEngineInvariants where
  handle_nonNil := by
    intro g s hg
    simp only [packHandle]
    bv_decide

  handle_roundtrip_slot := by
    intro g s
    simp only [packHandle, unpackSlot]
    bv_decide

  handle_roundtrip_gen := by
    intro g s
    simp only [packHandle, unpackGen]
    bv_decide

  handle_injective := by
    intro g1 g2 s1 s2 h
    simp only [packHandle] at h
    constructor
    · bv_decide
    · bv_decide

  bumpGen_nonZero := by
    intro g
    simp only [bumpGen]
    split
    · bv_decide
    · bv_decide

  drawKey_bijective := by
    intro k
    cases k with
    | mk pass layer translucent shader texture mesh depth =>
      cases translucent with
      | false =>
        simp only [encodeDrawKey, decodeDrawKey, Bool.not_false, Bool.false_eq_true, ite_true, ite_false]
        split
        · congr 1 <;> first | rfl | bv_decide
        · exfalso; bv_decide
      | true =>
        simp only [encodeDrawKey, decodeDrawKey, Bool.not_true, Bool.false_eq_true, ite_true, ite_false]
        split
        · exfalso; bv_decide
        · congr 1 <;> first | rfl | bv_decide

  drawKey_pass_order := by
    intro k1 k2 hp
    cases k1 with
    | mk p1 l1 t1 sh1 tx1 m1 d1 =>
      cases k2 with
      | mk p2 l2 t2 sh2 tx2 m2 d2 =>
        cases t1 <;> cases t2 <;> (
          simp only [encodeDrawKey]
          bv_decide
        )

  drawKey_opaque_before_translucent := by
    intro k1 k2 hp hl ht1 ht2
    cases k1 with
    | mk p1 l1 t1 sh1 tx1 m1 d1 =>
      cases k2 with
      | mk p2 l2 t2 sh2 tx2 m2 d2 =>
        subst ht1 ht2
        simp only [encodeDrawKey]
        bv_decide

  drawKey_opaque_shader_grouped := by
    intro k1 k2 hp hl ht1 ht2 hsh
    cases k1 with
    | mk p1 l1 t1 sh1 tx1 m1 d1 =>
      cases k2 with
      | mk p2 l2 t2 sh2 tx2 m2 d2 =>
        subst ht1 ht2
        simp only [encodeDrawKey]
        bv_decide

  drawKey_translucent_back_to_front := by
    intro k1 k2 hp hl ht1 ht2 hd
    cases k1 with
    | mk p1 l1 t1 sh1 tx1 m1 d1 =>
      cases k2 with
      | mk p2 l2 t2 sh2 tx2 m2 d2 =>
        subst ht1 ht2
        simp only [encodeDrawKey]
        bv_decide

  delta_reconstructs_live := by
    intro live1 live2 sameGen
    simp only [reconstructLive, destroyedMask, spawnedMask]
    bv_decide

  delta_spawned_updated_disjoint := by
    intro live1 live2 sameGen colDiff
    simp only [spawnedMask, updatedMask]
    bv_decide

  delta_destroyed_updated_disjoint := by
    intro live1 live2 sameGen colDiff
    simp only [destroyedMask, updatedMask]
    bv_decide

  delta_live2_partition := by
    intro live1 live2 sameGen colDiff
    simp only [spawnedMask, updatedMask, unchangedMask]
    bv_decide

  clampSigned24_idempotent := by
    intro x
    simp only [clampSigned24, minQ10, maxQ10]
    bv_decide

  signed24_decode_encode := by
    intro x
    simp only [decodeSigned24, encodeSigned24, clampSigned24, minQ10, maxQ10]
    bv_decide

  signed24_roundtrip_wire := by
    intro w
    simp only [encodeSigned24, decodeSigned24, clampSigned24, minQ10, maxQ10]
    bv_decide

  checkAlignedSlice_sound := by
    intro fileSize offset count stride h
    simp only [checkAlignedSlice, Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
    rcases h with ⟨⟨h_mod, h_off_fs⟩, h_bytes⟩
    have h_off_lt : offset.toNat < 2^32 := offset.isLt
    have h_fs_lt : fileSize.toNat < 2^32 := fileSize.isLt
    have h_cnt_lt : count.toNat < 2^32 := count.isLt
    have h_str_lt : stride.toNat < 2^32 := stride.isLt
    constructor
    · have h_trunc : offset.truncate 4 = 0#4 := by bv_decide
      have h_nat := congrArg BitVec.toNat h_trunc
      simpa [BitVec.truncate_eq_setWidth, BitVec.toNat_setWidth] using h_nat
    · have h_off_le : offset.toNat ≤ fileSize.toNat := by
        rw [BitVec.le_def] at h_off_fs
        simpa [BitVec.zeroExtend, BitVec.toNat_setWidth,
               Nat.mod_eq_of_lt (by omega : offset.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : fileSize.toNat < 2^64)] using h_off_fs
      rw [BitVec.le_def, BitVec.toNat_mul, BitVec.toNat_sub_of_le h_off_fs] at h_bytes
      have h_mul_lt : count.toNat * stride.toNat < 2^64 := by
        calc count.toNat * stride.toNat < 2^32 * 2^32 := Nat.mul_lt_mul'' h_cnt_lt h_str_lt
          _ = 2^64 := by decide
      simp only [BitVec.zeroExtend, BitVec.toNat_setWidth,
                 Nat.mod_eq_of_lt (by omega : count.toNat < 2^64),
                 Nat.mod_eq_of_lt (by omega : stride.toNat < 2^64),
                 Nat.mod_eq_of_lt (by omega : fileSize.toNat < 2^64),
                 Nat.mod_eq_of_lt (by omega : offset.toNat < 2^64),
                 Nat.mod_eq_of_lt h_mul_lt] at h_bytes
      omega

  checkImageSubrectRgba_sound := by
    intro bufLen width height rx ry rw rh h
    simp only [checkImageSubrectRgba, Bool.and_eq_true, decide_eq_true_eq] at h
    rcases h with ⟨⟨⟨⟨hw, hh⟩, hpix⟩, hrx⟩, hry⟩
    have h_w_lt : width.toNat < 2^32 := width.isLt
    have h_h_lt : height.toNat < 2^32 := height.isLt
    have h_b_lt : bufLen.toNat < 2^32 := bufLen.isLt
    have h_rx_lt : rx.toNat < 2^32 := rx.isLt
    have h_ry_lt : ry.toNat < 2^32 := ry.isLt
    have h_rw_lt : rw.toNat < 2^32 := rw.isLt
    have h_rh_lt : rh.toNat < 2^32 := rh.isLt
    have h_mul_lt : width.toNat * height.toNat < 2^64 := by
      calc width.toNat * height.toNat < 2^32 * 2^32 := Nat.mul_lt_mul'' h_w_lt h_h_lt
        _ = 2^64 := by decide
    change 0#64 < width.zeroExtend 64 at hw
    change 0#64 < height.zeroExtend 64 at hh
    rw [BitVec.lt_def] at hw hh
    rw [BitVec.le_def, BitVec.toNat_mul, BitVec.toNat_ushiftRight] at hpix
    rw [BitVec.le_def, BitVec.toNat_add] at hrx hry
    simp only [BitVec.zeroExtend, BitVec.toNat_setWidth,
               Nat.mod_eq_of_lt (by omega : width.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : height.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : bufLen.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : rx.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : rw.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : ry.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : rh.toNat < 2^64),
               Nat.mod_eq_of_lt h_mul_lt,
               Nat.mod_eq_of_lt (by omega : rx.toNat + rw.toNat < 2^64),
               Nat.mod_eq_of_lt (by omega : ry.toNat + rh.toNat < 2^64),
               BitVec.toNat_ofNat, Nat.zero_mod, Nat.shiftRight_eq_div_pow] at hw hh hpix hrx hry
    omega

  kernelsDisjoint_sound := by
    intro a b c h
    simp only [kernelsDisjoint, Bool.and_eq_true, List.all_eq_true, Bool.not_eq_true'] at h
    rcases h with ⟨ha, hb⟩
    refine ⟨?_, ?_, ?_⟩
    · rintro ⟨hc1, hc2⟩
      have := ha c hc1
      simp_all
    · rintro ⟨hc1, hc2⟩
      have := ha c hc1
      simp_all
    · rintro ⟨hc1, hc2⟩
      have := hb c hc1
      simp_all

end TrenchGen.Proofs
#print axioms TrenchGen.Proofs.allEngineInvariantsHold
