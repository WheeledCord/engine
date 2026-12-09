import TrenchGen.Spec

namespace TrenchGen.ParseSchema

open TrenchGen.Spec

private inductive SExpr where
  | atom (s : String)
  | str (s : String)
  | list (xs : List SExpr)
  deriving Repr

private inductive Token where
  | lparen
  | rparen
  | atom (s : String)
  | str (s : String)
  deriving Repr

private def isDelim (c : Char) : Bool :=
  c.isWhitespace || c == '(' || c == ')' || c == ';' || c == '"'

private def skipLineComment : List Char → List Char
  | [] => []
  | '\n' :: rest => rest
  | _ :: rest => skipLineComment rest

private def readString (cs : List Char) (acc : List Char) : Except String (String × List Char) :=
  match cs with
  | [] => .error "Unterminated string literal in schema"
  | '"' :: rest => .ok (String.ofList acc.reverse, rest)
  | '\\' :: c :: rest =>
    let ch := match c with
      | 'n' => '\n'
      | 't' => '\t'
      | 'r' => '\r'
      | '\\' => '\\'
      | '"' => '"'
      | other => other
    readString rest (ch :: acc)
  | '\\' :: [] => .error "Unterminated escape sequence in schema string"
  | c :: rest => readString rest (c :: acc)

private def readAtom (cs : List Char) (acc : List Char) : String × List Char :=
  match cs with
  | [] => (String.ofList acc.reverse, [])
  | c :: rest =>
    if isDelim c then
      (String.ofList acc.reverse, c :: rest)
    else
      readAtom rest (c :: acc)

private partial def tokenizeGo (cs : List Char) (acc : List Token) : Except String (List Token) :=
  match cs with
  | [] => .ok acc.reverse
  | c :: rest =>
    if c.isWhitespace then
      tokenizeGo rest acc
    else if c == ';' then
      tokenizeGo (skipLineComment rest) acc
    else if c == '(' then
      tokenizeGo rest (.lparen :: acc)
    else if c == ')' then
      tokenizeGo rest (.rparen :: acc)
    else if c == '"' then do
      let (s, rest') ← readString rest []
      tokenizeGo rest' (.str s :: acc)
    else
      let (a, rest') := readAtom (c :: rest) []
      tokenizeGo rest' (.atom a :: acc)

private def parseTokensGo (toks : List Token) (stack : List (List SExpr)) (cur : List SExpr) :
    Except String (List SExpr) :=
  match toks with
  | [] =>
    if stack.isEmpty then
      .ok cur.reverse
    else
      .error "Unclosed '(' in schema"
  | .atom a :: rest => parseTokensGo rest stack (.atom a :: cur)
  | .str s :: rest => parseTokensGo rest stack (.str s :: cur)
  | .lparen :: rest => parseTokensGo rest (cur :: stack) []
  | .rparen :: rest =>
    match stack with
    | [] => .error "Unexpected ')' in schema"
    | parent :: stack' =>
      parseTokensGo rest stack' (.list cur.reverse :: parent)

private def parseSExprs (src : String) : Except String (List SExpr) := do
  let toks ← tokenizeGo src.toList []
  parseTokensGo toks [] []

private def isValidIdent (s : String) : Bool :=
  match s.toList with
  | [] => false
  | c :: cs =>
    (c.isAlpha || c == '_') &&
    cs.all fun ch => ch.isAlphanum || ch == '_' || ch == '-'

private def expectIdent : SExpr → Except String String
  | .str s | .atom s =>
    if isValidIdent s then .ok s
    else .error s!"Invalid identifier '{s}' (must start with letter/_ and contain only alphanumerics, _, -)"
  | .list _ => .error "Expected string or symbol identifier, got list"

private def expectName : SExpr → Except String String
  | .str s => if s.isEmpty then .error "Expected non-empty name string" else .ok s
  | .atom s => if s.isEmpty then .error "Expected non-empty identifier" else .ok s
  | .list _ => .error "Expected string or symbol, got list"

private def expectText : SExpr → Except String String
  | .str s =>
    if s.isEmpty || s.toList.all Char.isWhitespace then .error "Expected non-empty default expression"
    else .ok s
  | .atom s =>
    if s.isEmpty then .error "Expected non-empty default expression"
    else .ok s
  | .list _ => .error "Expected string or atom, got list"

private def expectNat : SExpr → Except String Nat
  | .atom s =>
    match s.toNat? with
    | some n => .ok n
    | none => .error s!"Expected unsigned integer, got '{s}'"
  | _ => .error "Expected unsigned integer"

private def expectBool : SExpr → Except String Bool
  | .atom "#t" | .atom "true" => .ok true
  | .atom "#f" | .atom "false" => .ok false
  | _ => .error "Expected boolean (#t or #f)"

private def parseFieldType : SExpr → Except String FieldType
  | .atom "bool" => .ok .bool
  | .atom "i32" => .ok .i32
  | .atom "u32" => .ok .u32
  | .atom "f32" => .ok .f32
  | .atom "vec2" => .ok .vec2
  | .atom "vec3" => .ok .vec3
  | .atom "quat" => .ok .quat
  | .atom "color" => .ok .color
  | .atom "q10" | .atom "q10_coord" | .atom "q10Coord" => .ok .q10Coord
  | .list [.atom "handle", target] => do
    let t ← expectIdent target
    .ok (.handle t)
  | _ => .error "Unknown field type (expected bool, i32, u32, f32, vec2, vec3, quat, color, q10, or (handle \"target\"))"

private def parseFieldArgs (args : List SExpr) : Except String FieldDecl :=
  match args with
  | [nameExpr, tyExpr, netExpr] => do
    let name ← expectIdent nameExpr
    let ty ← parseFieldType tyExpr
    let networked ← expectBool netExpr
    .ok { name, ty, networked, defaultC := "0" }
  | [nameExpr, tyExpr, netExpr, defExpr] => do
    let name ← expectIdent nameExpr
    let ty ← parseFieldType tyExpr
    let networked ← expectBool netExpr
    let defaultC ← expectText defExpr
    .ok { name, ty, networked, defaultC }
  | _ => .error "Field declaration must be (name type networked? [default-c])"

private def parseField : SExpr → Except String FieldDecl
  | .list (.atom "field" :: rest) =>
    match rest with
    | [tyCandidate, netCandidate] | [tyCandidate, netCandidate, _] =>
      -- Distinguish a field literally named "field" (field type #t [def]) from (field name type #t [def])
      match parseFieldType tyCandidate, expectBool netCandidate with
      | .ok _, .ok _ => parseFieldArgs (.atom "field" :: rest)
      | _, _ => parseFieldArgs rest
    | _ => parseFieldArgs rest
  | .list xs => parseFieldArgs xs
  | _ => .error "Expected field declaration list"

private def collectFieldExprs (items : List SExpr) : Except String (List FieldDecl) := do
  let mut out : List FieldDecl := []
  let mut seen : List String := []
  for item in items do
    match item with
    | .list (.atom "fields" :: fs) =>
      for fExpr in fs do
        let f ← parseField fExpr
        if seen.contains f.name then
          throw s!"Duplicate field '{f.name}'"
        seen := f.name :: seen
        out := out ++ [f]
    | _ =>
      let f ← parseField item
      if seen.contains f.name then
        throw s!"Duplicate field '{f.name}'"
      seen := f.name :: seen
      out := out ++ [f]
  return out

private def parseIdExpr : SExpr → Except String Nat
  | .list [.atom "id", e] | .list [.atom "kind-id", e] => expectNat e
  | e => expectNat e

private def parseCapExpr : SExpr → Except String Nat
  | .list [.atom "capacity", e] => expectNat e
  | e => expectNat e

private def parseKind (args : List SExpr) : Except String KindSchema :=
  match args with
  | nameExpr :: idExpr :: capExpr :: fieldItems => do
    let name ← expectIdent nameExpr
    let kindId ← parseIdExpr idExpr
    let capacity ← parseCapExpr capExpr
    if kindId < 4 || kindId > 255 then
      throw s!"Invalid kindId for '{name}': {kindId} (game extension kinds must be in 4..255)"
    let fields ← collectFieldExprs fieldItems
    let k : KindSchema := { name, kindId, capacity, fields }
    if !kindCapacityValid k then
      throw s!"Invalid capacity for kind '{name}': {capacity} (must be > 0, <= 1048576, multiple of 64)"
    return k
  | _ => .error "Kind declaration must be (kind <name> <id> <capacity> <fields...>)"

private def parseColRef : SExpr → Except String ColRef
  | .list [.atom "col", kindExpr, fieldExpr] => do
    let kind ← expectIdent kindExpr
    let field ← expectIdent fieldExpr
    .ok { kind, field }
  | .list [kindExpr, fieldExpr] => do
    let kind ← expectIdent kindExpr
    let field ← expectIdent fieldExpr
    .ok { kind, field }
  | _ => .error "Expected column reference (<kind> <field>)"

private def parseKernel : SExpr → Except String KernelDecl
  | .list (.atom "kernel" :: nameExpr :: clauses) => do
    let name ← expectName nameExpr
    let mut reads : List ColRef := []
    let mut writes : List ColRef := []
    for clause in clauses do
      match clause with
      | .list (.atom "reads" :: refs) | .list (.atom "read" :: refs) =>
        for r in refs do
          let cr ← parseColRef r
          reads := reads ++ [cr]
      | .list (.atom "writes" :: refs) | .list (.atom "write" :: refs) =>
        for w in refs do
          let cr ← parseColRef w
          writes := writes ++ [cr]
      | _ => throw s!"Invalid kernel clause in '{name}': expected (reads ...) or (writes ...)"
    return { name, reads, writes }
  | _ => .error "Expected (kernel <name> (reads ...) (writes ...))"

private def parseStratum (args : List SExpr) : Except String (String × List KernelDecl) :=
  match args with
  | nameExpr :: kernelExprs => do
    let name ← expectName nameExpr
    let kernels ← kernelExprs.mapM parseKernel
    if !stratumValid kernels then
      throw s!"Stratum '{name}' failed read/write disjointness validation (hazard detected)"
    return (name, kernels)
  | [] => .error "Stratum declaration must be (stratum <name> <kernel>...)"

structure ParsedSchema where
  kinds  : List KindSchema
  strata : List (String × List KernelDecl)
  deriving Repr

def parseSchema (src : String) : Except String ParsedSchema := do
  let exprs ← parseSExprs src
  let mut kinds : List KindSchema := []
  let mut strata : List (String × List KernelDecl) := []
  let mut seenNames : List String := []
  let mut seenIds : List Nat := []
  for expr in exprs do
    match expr with
    | .list (.atom "kind" :: rest) =>
      let k ← parseKind rest
      if seenNames.contains k.name then
        throw s!"Duplicate kind name '{k.name}'"
      if seenIds.contains k.kindId then
        throw s!"Duplicate kind id {k.kindId}"
      seenNames := k.name :: seenNames
      seenIds := k.kindId :: seenIds
      kinds := kinds ++ [k]
    | .list (.atom "stratum" :: rest) =>
      let s ← parseStratum rest
      strata := strata ++ [s]
    | _ => throw "Top-level schema forms must be (kind ...) or (stratum ...)"
  return { kinds, strata }

end TrenchGen.ParseSchema
