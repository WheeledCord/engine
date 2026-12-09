;; Test game extension schema for headless_sim and TrenchScriptMealy verification.

(kind "game_state" 4 64
  ("seed"    i32   #t "0")
  ("phase"   i32   #t "0")
  ("phase_t" f32   #t "0.0f")
  ("active"  bool  #t)
  ("tint"    color #t "(TrenchColor){255, 255, 255, 255}"))

(kind "unit" 5 64
  ("owner"      (handle "body") #t "0u")
  ("pos_x"      q10             #t "0")
  ("pos_y"      q10             #t "0")
  ("pos_z"      q10             #t "0")
  ("hp"         i32             #t "100")
  ("score"      u32             #t "0u")
  ("speed"      f32             #t "1.5f")
  ("dead"       bool            #t "false")
  ("walk_phase" f32             #f "0.0f"))

(kind "projectile" 6 128
  ("shooter" (handle "unit") #t "0u")
  ("pos_x"   q10             #t "0")
  ("vel_x"   f32             #t "0.0f")
  ("active"  bool            #t "false"))

(stratum "game_ext_stratum"
  (kernel "advance_projectiles"
    (reads  ("projectile" "vel_x"))
    (writes ("projectile" "pos_x")))
  (kernel "unit_anim"
    (reads  ("unit" "speed"))
    (writes ("unit" "walk_phase"))))
