import TrenchGen.Spec
import TrenchGen.Proofs
import TrenchGen.EmitC
import TrenchGen.EngineSchema

structure GenOptions where
  outDir  : Option System.FilePath := none
  coreDir : Option System.FilePath := none
  scmOut  : Option System.FilePath := none

private def parseArgsGo : List String → GenOptions → Except String GenOptions
  | [], opts => .ok opts
  | "--out-dir" :: dir :: rest, opts =>
    parseArgsGo rest { opts with outDir := some (System.FilePath.mk dir) }
  | "--core-dir" :: dir :: rest, opts =>
    parseArgsGo rest { opts with coreDir := some (System.FilePath.mk dir) }
  | "--scm-out" :: path :: rest, opts =>
    parseArgsGo rest { opts with scmOut := some (System.FilePath.mk path) }
  | _, _ => .error "Usage: trench_gen [--out-dir <path>] [--core-dir <path>] [--scm-out <path>]"

private def parseArgs (args : List String) : Except String GenOptions :=
  parseArgsGo args {}

private def writeCoreFiles (dir : System.FilePath) (schemaH schemaC : String) : IO Unit := do
  IO.FS.createDirAll dir
  IO.FS.writeFile (dir / "trench_verified.h") TrenchGen.EmitC.emitVerifiedHeader
  IO.FS.writeFile (dir / "trench_schema_gen.h") schemaH
  IO.FS.writeFile (dir / "trench_schema_gen.c") schemaC

def main (args : List String) : IO UInt32 := do
  let _ := TrenchGen.Proofs.allEngineInvariantsHold
  match parseArgs args with
  | .error msg =>
    IO.eprintln msg
    return 1
  | .ok opts =>
    match TrenchGen.EmitC.emitSchemaFiles TrenchGen.EngineSchema.engineKinds TrenchGen.EngineSchema.engineStrata with
    | .error err =>
      IO.eprintln s!"Schema validation failed: {err}"
      return 1
    | .ok (schemaH, schemaC) =>
      let schemeSchema := TrenchGen.EmitC.emitSchemeSchema TrenchGen.EngineSchema.engineKinds
      -- Standalone output: an explicit --out-dir, or the default when no other destination is given.
      let standaloneDir :=
        match opts.outDir with
        | some dir => some dir
        | none =>
          if opts.coreDir.isNone && opts.scmOut.isNone then
            some (System.FilePath.mk "generated")
          else
            none
      if let some dir := standaloneDir then
        writeCoreFiles dir schemaH schemaC
        let scmPath := dir / "trench_schema_gen.scm"
        IO.FS.writeFile scmPath schemeSchema
        IO.println s!"Generated {dir / "trench_verified.h"}, {dir / "trench_schema_gen.h"}, {dir / "trench_schema_gen.c"}, {scmPath}"
      if let some dir := opts.coreDir then
        writeCoreFiles dir schemaH schemaC
        IO.println s!"Generated {dir / "trench_verified.h"}, {dir / "trench_schema_gen.h"}, {dir / "trench_schema_gen.c"}"
      if let some path := opts.scmOut then
        match path.parent with
        | some parent =>
          if !parent.toString.isEmpty then
            IO.FS.createDirAll parent
        | none => pure ()
        IO.FS.writeFile path schemeSchema
        IO.println s!"Generated {path}"
      return 0
