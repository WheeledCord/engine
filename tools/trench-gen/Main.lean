import TrenchGen.Spec
import TrenchGen.Proofs
import TrenchGen.ExtendedProofs
import TrenchGen.EmitC
import TrenchGen.EngineSchema
import TrenchGen.ParseSchema

structure GenOptions where
  outDir    : Option System.FilePath := none
  coreDir   : Option System.FilePath := none
  scmOut    : Option System.FilePath := none
  schemaIn  : Option System.FilePath := none
  headerOut : Option System.FilePath := none
  sourceOut : Option System.FilePath := none

private def usage : String :=
  "Usage: trench_gen [--out-dir <path>] [--core-dir <path>] [--scm-out <path>] [--schema <path.scm> --header-out <h> --source-out <c>]"

private def parseArgsGo : List String → GenOptions → Except String GenOptions
  | [], opts => .ok opts
  | "--out-dir" :: dir :: rest, opts =>
    parseArgsGo rest { opts with outDir := some (System.FilePath.mk dir) }
  | "--core-dir" :: dir :: rest, opts =>
    parseArgsGo rest { opts with coreDir := some (System.FilePath.mk dir) }
  | "--scm-out" :: path :: rest, opts =>
    parseArgsGo rest { opts with scmOut := some (System.FilePath.mk path) }
  | "--schema" :: path :: rest, opts =>
    parseArgsGo rest { opts with schemaIn := some (System.FilePath.mk path) }
  | "--header-out" :: path :: rest, opts =>
    parseArgsGo rest { opts with headerOut := some (System.FilePath.mk path) }
  | "--source-out" :: path :: rest, opts =>
    parseArgsGo rest { opts with sourceOut := some (System.FilePath.mk path) }
  | _, _ => .error usage

private def parseArgs (args : List String) : Except String GenOptions :=
  parseArgsGo args {}

private def ensureParentDir (path : System.FilePath) : IO Unit := do
  match path.parent with
  | some parent =>
    if !parent.toString.isEmpty then
      IO.FS.createDirAll parent
  | none => pure ()

private def writeCoreFiles (dir : System.FilePath) (schemaH schemaC : String) : IO Unit := do
  IO.FS.createDirAll dir
  IO.FS.writeFile (dir / "trench_verified.h") TrenchGen.EmitC.emitVerifiedHeader
  IO.FS.writeFile (dir / "trench_schema_gen.h") schemaH
  IO.FS.writeFile (dir / "trench_schema_gen.c") schemaC

private def guardFromPath (path : System.FilePath) : String :=
  let base := path.fileName.getD "TRENCH_EXT_SCHEMA_GEN_H"
  let chars := base.toList.map fun c =>
    if c.isAlphanum then c.toUpper else '_'
  let s := String.ofList chars
  if s.startsWith "TRENCH_" then s else "TRENCH_EXT_" ++ s

def main (args : List String) : IO UInt32 := do
  let _ := TrenchGen.Proofs.allEngineInvariantsHold
  let _ := TrenchGen.ExtendedProofs.allExtendedInvariantsHold
  match parseArgs args with
  | .error msg =>
    IO.eprintln msg
    return 1
  | .ok opts =>
    match opts.schemaIn with
    | some schemaPath =>
      let src ← try
        IO.FS.readFile schemaPath
      catch e =>
        IO.eprintln s!"Failed to read schema '{schemaPath}': {e}"
        return 1
      match TrenchGen.ParseSchema.parseSchema src with
      | .error err =>
        IO.eprintln s!"Schema parse/validation failed ({schemaPath}): {err}"
        return 1
      | .ok parsed =>
        let (hPath, cPath) ←
          match opts.headerOut, opts.sourceOut, opts.outDir with
          | some h, some c, _ => pure (h, c)
          | none, none, some dir =>
            let stem := schemaPath.fileStem.getD "game_ext"
            pure (dir / s!"{stem}_schema_gen.h", dir / s!"{stem}_schema_gen.c")
          | _, _, _ =>
            IO.eprintln "--schema requires --header-out <h> and --source-out <c> (or --out-dir <dir>)"
            return 1
        let guard := guardFromPath hPath
        let hdrInclude := hPath.fileName.getD "trench_ext_gen.h"
        match TrenchGen.EmitC.emitSchemaFilesNamed parsed.kinds parsed.strata guard hdrInclude with
        | .error err =>
          IO.eprintln s!"Schema validation failed ({schemaPath}): {err}"
          return 1
        | .ok (schemaH, schemaC) =>
          ensureParentDir hPath
          ensureParentDir cPath
          IO.FS.writeFile hPath schemaH
          IO.FS.writeFile cPath schemaC
          if let some scmPath := opts.scmOut then
            ensureParentDir scmPath
            IO.FS.writeFile scmPath (TrenchGen.EmitC.emitSchemeSchema parsed.kinds)
          IO.println s!"Generated {hPath}, {cPath}"
          return 0
    | none =>
      match TrenchGen.EmitC.emitSchemaFiles TrenchGen.EngineSchema.engineKinds TrenchGen.EngineSchema.engineStrata with
      | .error err =>
        IO.eprintln s!"Schema validation failed: {err}"
        return 1
      | .ok (schemaH, schemaC) =>
        let schemeSchema := TrenchGen.EmitC.emitSchemeSchema TrenchGen.EngineSchema.engineKinds
        let standaloneDir :=
          match opts.outDir with
          | some dir => some dir
          | none =>
            if opts.coreDir.isNone && opts.scmOut.isNone && opts.headerOut.isNone && opts.sourceOut.isNone then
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
          ensureParentDir path
          IO.FS.writeFile path schemeSchema
          IO.println s!"Generated {path}"
        if let some hPath := opts.headerOut then
          ensureParentDir hPath
          IO.FS.writeFile hPath schemaH
        if let some cPath := opts.sourceOut then
          ensureParentDir cPath
          IO.FS.writeFile cPath schemaC
        return 0
