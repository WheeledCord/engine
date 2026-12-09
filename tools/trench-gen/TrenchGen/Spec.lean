/-
  TrenchGen.Spec — Locked Formal Specification for Trench Engine Code Synthesis.
  DO NOT MODIFY THIS FILE WHEN PROVING OR IMPLEMENTING CODEGEN.
  All theorem obligations in `VerifiedEngineInvariants` must be discharged in
  `TrenchGen/Proofs.lean` without `sorry` or custom `axiom` declarations.
-/

namespace TrenchGen.Spec

/-! ## 1. 32-Bit Generational Handle Algebra (`[gen:12 | slot:20]`, `0 = nil`) -/

def packHandle (gen : BitVec 12) (slot : BitVec 20) : BitVec 32 :=
  (gen.zeroExtend 32 <<< 20) ||| slot.zeroExtend 32

def unpackSlot (h : BitVec 32) : BitVec 20 :=
  h.truncate 20

def unpackGen (h : BitVec 32) : BitVec 12 :=
  (h >>> 20).truncate 12

def bumpGen (g : BitVec 12) : BitVec 12 :=
  let next := g + 1#12
  if next == 0#12 then 1#12 else next

/-! ## 2. 64-Bit Radix-Sorted GL 2.1 Draw Command Key Algebra -/

structure DrawKeyFields where
  pass        : BitVec 4
  layer       : BitVec 4
  translucent : Bool
  shader      : BitVec 11
  texture     : BitVec 12
  mesh        : BitVec 12
  depth       : BitVec 20
  deriving DecidableEq, Repr

def encodeDrawKey (k : DrawKeyFields) : BitVec 64 :=
  let hdr : BitVec 64 :=
    (k.pass.zeroExtend 64 <<< 60) |||
    (k.layer.zeroExtend 64 <<< 56) |||
    ((if k.translucent then 1#64 else 0#64) <<< 55)
  if !k.translucent then
    hdr |||
    (k.shader.zeroExtend 64 <<< 44) |||
    (k.texture.zeroExtend 64 <<< 32) |||
    (k.mesh.zeroExtend 64 <<< 20) |||
    k.depth.zeroExtend 64
  else
    hdr |||
    ((~~~k.depth).zeroExtend 64 <<< 35) |||
    (k.shader.zeroExtend 64 <<< 24) |||
    (k.texture.zeroExtend 64 <<< 12) |||
    k.mesh.zeroExtend 64

def decodeDrawKey (raw : BitVec 64) : DrawKeyFields :=
  let pass : BitVec 4 := (raw >>> 60).truncate 4
  let layer : BitVec 4 := (raw >>> 56).truncate 4
  let trans : Bool := ((raw >>> 55).truncate 1) == 1#1
  if !trans then
    { pass := pass
      layer := layer
      translucent := false
      shader := (raw >>> 44).truncate 11
      texture := (raw >>> 32).truncate 12
      mesh := (raw >>> 20).truncate 12
      depth := raw.truncate 20 }
  else
    { pass := pass
      layer := layer
      translucent := true
      depth := ~~~((raw >>> 35).truncate 20)
      shader := (raw >>> 24).truncate 11
      texture := (raw >>> 12).truncate 12
      mesh := raw.truncate 12 }

/-! ## 3. 64-Bit Columnar Occupancy & Snapshot XOR-Delta Algebra -/

def spawnedMask (live1 live2 sameGen : BitVec 64) : BitVec 64 :=
  live2 &&& ~~~(live1 &&& sameGen)

def destroyedMask (live1 live2 sameGen : BitVec 64) : BitVec 64 :=
  live1 &&& ~~~(live2 &&& sameGen)

def updatedMask (live1 live2 sameGen colDiff : BitVec 64) : BitVec 64 :=
  live1 &&& live2 &&& sameGen &&& colDiff

def unchangedMask (live1 live2 sameGen colDiff : BitVec 64) : BitVec 64 :=
  live1 &&& live2 &&& sameGen &&& ~~~colDiff

def reconstructLive (live1 destroyed spawned : BitVec 64) : BitVec 64 :=
  (live1 &&& ~~~destroyed) ||| spawned

/-! ## 4. Idempotent Signed 24-Bit Q10 Network Coordinate Quantizer -/

def minQ10 : BitVec 32 := 0xFF800000#32 -- -8,388,608 (~ -8192m at 1/1024m)
def maxQ10 : BitVec 32 := 0x007FFFFF#32 -- +8,388,607 (~ +8192m at 1/1024m)

def clampSigned24 (x : BitVec 32) : BitVec 32 :=
  if x.slt minQ10 then minQ10
  else if maxQ10.slt x then maxQ10
  else x

def encodeSigned24 (x : BitVec 32) : BitVec 24 :=
  (clampSigned24 x).truncate 24

def decodeSigned24 (w : BitVec 24) : BitVec 32 :=
  w.signExtend 32

/-! ## 5. EverParse-Style Overflow-Safe Binary `_c` Chunk & Image Validators -/

def checkAlignedSlice (fileSize offset count stride : BitVec 32) : Bool :=
  let fs64 := fileSize.zeroExtend 64
  let off64 := offset.zeroExtend 64
  let bytes64 := (count.zeroExtend 64) * (stride.zeroExtend 64)
  ((off64 &&& 15#64) == 0#64) && (off64 <= fs64) && (bytes64 <= fs64 - off64)

def checkImageSubrectRgba (bufLen width height rx ry rw rh : BitVec 32) : Bool :=
  let w64 := width.zeroExtend 64
  let h64 := height.zeroExtend 64
  let pixels64 := w64 * h64
  let capPixels64 := (bufLen.zeroExtend 64) >>> 2
  (w64 > 0#64) && (h64 > 0#64) &&
  (pixels64 <= capPixels64) &&
  ((rx.zeroExtend 64) + (rw.zeroExtend 64) <= w64) &&
  ((ry.zeroExtend 64) + (rh.zeroExtend 64) <= h64)

/-! ## 6. Declarative World Schema & Stratum Read/Write Non-Interference -/

inductive FieldType where
  | bool
  | i32
  | u32
  | f32
  | vec2
  | vec3
  | quat
  | color
  | q10Coord   -- idempotent 24-bit wire quantized Q10 coordinate (stored as int32_t)
  | handle (targetKind : String)
  deriving DecidableEq, Repr

structure FieldDecl where
  name      : String
  ty        : FieldType
  networked : Bool := true
  defaultC  : String := "0"
  deriving DecidableEq, Repr

structure KindSchema where
  name     : String
  kindId   : Nat
  capacity : Nat
  fields   : List FieldDecl
  deriving DecidableEq, Repr

structure ColRef where
  kind  : String
  field : String
  deriving DecidableEq, Repr

structure KernelDecl where
  name   : String
  reads  : List ColRef
  writes : List ColRef
  deriving DecidableEq, Repr

def kernelsDisjoint (a b : KernelDecl) : Bool :=
  a.writes.all (fun c => !b.writes.contains c && !b.reads.contains c) &&
  b.writes.all (fun c => !a.writes.contains c && !a.reads.contains c)

def stratumValid : List KernelDecl → Bool
  | [] => true
  | k :: rest => rest.all (kernelsDisjoint k) && stratumValid rest

def kindCapacityValid (k : KindSchema) : Bool :=
  k.capacity > 0 && k.capacity % 64 == 0 && k.capacity <= 1048576

/-! ## 7. Master Proof Obligations (All Must Be Proven Without `sorry`) -/

structure VerifiedEngineInvariants : Prop where
  -- 1. Generational handles never alias 0 (nil) when gen != 0, roundtrip cleanly, and never wrap to 0
  handle_nonNil :
    ∀ (g : BitVec 12) (s : BitVec 20), g != 0#12 → packHandle g s != 0#32
  handle_roundtrip_slot :
    ∀ (g : BitVec 12) (s : BitVec 20), unpackSlot (packHandle g s) = s
  handle_roundtrip_gen :
    ∀ (g : BitVec 12) (s : BitVec 20), unpackGen (packHandle g s) = g
  handle_injective :
    ∀ (g1 g2 : BitVec 12) (s1 s2 : BitVec 20),
      packHandle g1 s1 = packHandle g2 s2 → g1 = g2 ∧ s1 = s2
  bumpGen_nonZero :
    ∀ (g : BitVec 12), bumpGen g != 0#12

  -- 2. 64-bit GL 2.1 sort keys preserve pass, layer, opaque<translucent, state grouping, back-to-front alpha, and full bijection
  drawKey_bijective :
    ∀ (k : DrawKeyFields), decodeDrawKey (encodeDrawKey k) = k
  drawKey_pass_order :
    ∀ (k1 k2 : DrawKeyFields), k1.pass < k2.pass → encodeDrawKey k1 < encodeDrawKey k2
  drawKey_opaque_before_translucent :
    ∀ (k1 k2 : DrawKeyFields),
      k1.pass = k2.pass → k1.layer = k2.layer →
      k1.translucent = false → k2.translucent = true →
      encodeDrawKey k1 < encodeDrawKey k2
  drawKey_opaque_shader_grouped :
    ∀ (k1 k2 : DrawKeyFields),
      k1.pass = k2.pass → k1.layer = k2.layer →
      k1.translucent = false → k2.translucent = false →
      k1.shader < k2.shader →
      encodeDrawKey k1 < encodeDrawKey k2
  drawKey_translucent_back_to_front :
    ∀ (k1 k2 : DrawKeyFields),
      k1.pass = k2.pass → k1.layer = k2.layer →
      k1.translucent = true → k2.translucent = true →
      k2.depth < k1.depth →
      encodeDrawKey k1 < encodeDrawKey k2

  -- 3. 64-bit columnar snapshot delta bitmasks reconstruct exact occupancy and partition live2 without aliasing
  delta_reconstructs_live :
    ∀ (live1 live2 sameGen : BitVec 64),
      reconstructLive live1 (destroyedMask live1 live2 sameGen) (spawnedMask live1 live2 sameGen) = live2
  delta_spawned_updated_disjoint :
    ∀ (live1 live2 sameGen colDiff : BitVec 64),
      (spawnedMask live1 live2 sameGen) &&& (updatedMask live1 live2 sameGen colDiff) = 0#64
  delta_destroyed_updated_disjoint :
    ∀ (live1 live2 sameGen colDiff : BitVec 64),
      (destroyedMask live1 live2 sameGen) &&& (updatedMask live1 live2 sameGen colDiff) = 0#64
  delta_live2_partition :
    ∀ (live1 live2 sameGen colDiff : BitVec 64),
      (spawnedMask live1 live2 sameGen) |||
      (updatedMask live1 live2 sameGen colDiff) |||
      (unchangedMask live1 live2 sameGen colDiff) = live2

  -- 4. Signed 24-bit Q10 network coordinate codec is idempotent (zero server/client quantization drift)
  clampSigned24_idempotent :
    ∀ (x : BitVec 32), clampSigned24 (clampSigned24 x) = clampSigned24 x
  signed24_decode_encode :
    ∀ (x : BitVec 32), decodeSigned24 (encodeSigned24 x) = clampSigned24 x
  signed24_roundtrip_wire :
    ∀ (w : BitVec 24), encodeSigned24 (decodeSigned24 w) = w

  -- 5. Overflow-safe binary `_c` slice and RGBA sub-rectangle validators imply true mathematical `Nat` bounds
  checkAlignedSlice_sound :
    ∀ (fileSize offset count stride : BitVec 32),
      checkAlignedSlice fileSize offset count stride = true →
      offset.toNat % 16 = 0 ∧ offset.toNat + count.toNat * stride.toNat ≤ fileSize.toNat
  checkImageSubrectRgba_sound :
    ∀ (bufLen width height rx ry rw rh : BitVec 32),
      checkImageSubrectRgba bufLen width height rx ry rw rh = true →
      width.toNat > 0 ∧ height.toNat > 0 ∧
      width.toNat * height.toNat * 4 ≤ bufLen.toNat ∧
      rx.toNat + rw.toNat ≤ width.toNat ∧
      ry.toNat + rh.toNat ≤ height.toNat

  -- 6. Stratum kernel Read/Write disjointness implies true non-interference
  kernelsDisjoint_sound :
    ∀ (a b : KernelDecl) (c : ColRef),
      kernelsDisjoint a b = true →
      ¬(c ∈ a.writes ∧ c ∈ b.writes) ∧
      ¬(c ∈ a.writes ∧ c ∈ b.reads) ∧
      ¬(c ∈ b.writes ∧ c ∈ a.reads)

end TrenchGen.Spec
