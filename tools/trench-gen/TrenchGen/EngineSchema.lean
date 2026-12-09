import TrenchGen.Spec

namespace TrenchGen.EngineSchema

open TrenchGen.Spec

def bodyKind : KindSchema :=
  { name := "body"
    kindId := 1
    capacity := 1024
    fields := [
      { name := "parent",          ty := .handle "body", networked := true,  defaultC := "0u" },
      { name := "pos_x",           ty := .q10Coord,      networked := true,  defaultC := "0" },
      { name := "pos_y",           ty := .q10Coord,      networked := true,  defaultC := "0" },
      { name := "pos_z",           ty := .q10Coord,      networked := true,  defaultC := "0" },
      { name := "prev_x",          ty := .q10Coord,      networked := false, defaultC := "0" },
      { name := "prev_y",          ty := .q10Coord,      networked := false, defaultC := "0" },
      { name := "prev_z",          ty := .q10Coord,      networked := false, defaultC := "0" },
      { name := "vel_x",           ty := .i32,           networked := true,  defaultC := "0" },
      { name := "vel_y",           ty := .i32,           networked := true,  defaultC := "0" },
      { name := "vel_z",           ty := .i32,           networked := true,  defaultC := "0" },
      { name := "yaw",             ty := .f32,           networked := true,  defaultC := "0.0f" },
      { name := "flags",           ty := .u32,           networked := true,  defaultC := "0u" },
      { name := "next_think_tick", ty := .u32,           networked := false, defaultC := "0u" }
    ] }

def renderableKind : KindSchema :=
  { name := "renderable"
    kindId := 2
    capacity := 1024
    fields := [
      { name := "body",       ty := .handle "body", networked := true, defaultC := "0u" },
      { name := "mesh_id",    ty := .u32,           networked := true, defaultC := "0u" },
      { name := "texture_id", ty := .u32,           networked := true, defaultC := "0u" },
      { name := "shader_id",  ty := .u32,           networked := true, defaultC := "0u" },
      { name := "tint",       ty := .color,         networked := true, defaultC := "(TrenchColor){255, 255, 255, 255}" },
      { name := "visible",    ty := .bool,          networked := true, defaultC := "true" }
    ] }

def isoActorKind : KindSchema :=
  { name := "iso_actor"
    kindId := 3
    capacity := 512
    fields := [
      { name := "parent",     ty := .handle "body", networked := true, defaultC := "0u" },
      { name := "hex_q",      ty := .i32,           networked := true, defaultC := "0" },
      { name := "hex_r",      ty := .i32,           networked := true, defaultC := "0" },
      { name := "elevation",  ty := .q10Coord,      networked := true, defaultC := "0" },
      { name := "facing",     ty := .i32,           networked := true, defaultC := "0" },
      { name := "anim_clip",  ty := .u32,           networked := true, defaultC := "0u" },
      { name := "anim_frame", ty := .u32,           networked := true, defaultC := "0u" }
    ] }

def tfGameKind : KindSchema :=
  { name := "tf_game"
    kindId := 4
    capacity := 64
    fields := [
      { name := "seed",           ty := .i32, networked := true, defaultC := "0" },
      { name := "phase",          ty := .i32, networked := true, defaultC := "0" },
      { name := "phase_t",        ty := .f32, networked := true, defaultC := "0.0f" },
      { name := "water_y",        ty := .f32, networked := true, defaultC := "0.0f" },
      { name := "water_started",  ty := .i32, networked := true, defaultC := "0" },
      { name := "pump_connected", ty := .i32, networked := true, defaultC := "0" },
      { name := "pump_at_pull",   ty := .i32, networked := true, defaultC := "0" },
      { name := "battery_hits",   ty := .i32, networked := true, defaultC := "0" },
      { name := "battery_fuse",   ty := .f32, networked := true, defaultC := "0.0f" }
    ] }

def tfSoldierKind : KindSchema :=
  { name := "tf_soldier"
    kindId := 5
    capacity := 64
    fields := [
      { name := "pos_x",      ty := .q10Coord, networked := true,  defaultC := "0" },
      { name := "pos_y",      ty := .q10Coord, networked := true,  defaultC := "0" },
      { name := "pos_z",      ty := .q10Coord, networked := true,  defaultC := "0" },
      { name := "yaw",        ty := .f32,      networked := true,  defaultC := "0.0f" },
      { name := "pitch",      ty := .f32,      networked := true,  defaultC := "0.0f" },
      { name := "speed",      ty := .f32,      networked := true,  defaultC := "0.0f" },
      { name := "arms_lost",  ty := .i32,      networked := true,  defaultC := "0" },
      { name := "legs_lost",  ty := .i32,      networked := true,  defaultC := "0" },
      { name := "ladder",     ty := .i32,      networked := true,  defaultC := "0" },
      { name := "gone_mask",  ty := .i32,      networked := true,  defaultC := "0" },
      { name := "bleeding",   ty := .i32,      networked := true,  defaultC := "0" },
      { name := "healing",    ty := .i32,      networked := true,  defaultC := "0" },
      { name := "dead",       ty := .i32,      networked := true,  defaultC := "0" },
      { name := "crouched",   ty := .i32,      networked := true,  defaultC := "0" },
      { name := "exposed",    ty := .i32,      networked := true,  defaultC := "0" },
      { name := "walk_phase", ty := .f32,      networked := false, defaultC := "0.0f" }
    ] }

def tfEnemyKind : KindSchema :=
  { name := "tf_enemy"
    kindId := 6
    capacity := 128
    fields := [
      { name := "slot",  ty := .i32,      networked := true, defaultC := "0" },
      { name := "pos_x", ty := .q10Coord, networked := true, defaultC := "0" },
      { name := "pos_y", ty := .q10Coord, networked := true, defaultC := "0" },
      { name := "pos_z", ty := .q10Coord, networked := true, defaultC := "0" },
      { name := "yaw",   ty := .f32,      networked := true, defaultC := "0.0f" },
      { name := "state", ty := .i32,      networked := true, defaultC := "0" },
      { name := "dead",  ty := .i32,      networked := true, defaultC := "0" }
    ] }

def tfShellKind : KindSchema :=
  { name := "tf_shell"
    kindId := 7
    capacity := 128
    fields := [
      { name := "pos_x",  ty := .q10Coord, networked := true, defaultC := "0" },
      { name := "pos_y",  ty := .q10Coord, networked := true, defaultC := "0" },
      { name := "pos_z",  ty := .q10Coord, networked := true, defaultC := "0" },
      { name := "vel_x",  ty := .f32,      networked := true, defaultC := "0.0f" },
      { name := "vel_y",  ty := .f32,      networked := true, defaultC := "0.0f" },
      { name := "vel_z",  ty := .f32,      networked := true, defaultC := "0.0f" },
      { name := "active", ty := .bool,     networked := true, defaultC := "false" }
    ] }

def tfPropKind : KindSchema :=
  { name := "tf_prop"
    kindId := 8
    capacity := 256
    fields := [
      { name := "parent",   ty := .handle "tf_soldier", networked := true, defaultC := "0u" },
      { name := "kind_tag", ty := .i32,                 networked := true, defaultC := "0" },
      { name := "pos_x",    ty := .q10Coord,            networked := true, defaultC := "0" },
      { name := "pos_y",    ty := .q10Coord,            networked := true, defaultC := "0" },
      { name := "pos_z",    ty := .q10Coord,            networked := true, defaultC := "0" },
      { name := "yaw",      ty := .f32,                 networked := true, defaultC := "0.0f" },
      { name := "carried",  ty := .bool,                networked := true, defaultC := "false" }
    ] }

def integrateVelocityKernel : KernelDecl :=
  { name := "integrate_velocity"
    reads := [
      { kind := "body", field := "vel_x" },
      { kind := "body", field := "vel_y" },
      { kind := "body", field := "vel_z" }
    ]
    writes := [
      { kind := "body", field := "pos_x" },
      { kind := "body", field := "pos_y" },
      { kind := "body", field := "pos_z" },
      { kind := "body", field := "prev_x" },
      { kind := "body", field := "prev_y" },
      { kind := "body", field := "prev_z" }
    ] }

def advanceTimersKernel : KernelDecl :=
  { name := "advance_timers"
    reads := [
      { kind := "body", field := "flags" }
    ]
    writes := [
      { kind := "body", field := "next_think_tick" }
    ] }

def stratum1Kernels : List KernelDecl :=
  [integrateVelocityKernel, advanceTimersKernel]

def engineKinds : List KindSchema :=
  [bodyKind, renderableKind, isoActorKind, tfGameKind, tfSoldierKind, tfEnemyKind, tfShellKind, tfPropKind]

def engineStrata : List (String × List KernelDecl) :=
  [("stratum_1", stratum1Kernels)]

theorem engineKindsValid : engineKinds.all kindCapacityValid = true := by
  decide

theorem stratum1Valid : stratumValid stratum1Kernels = true := by
  decide

end TrenchGen.EngineSchema
