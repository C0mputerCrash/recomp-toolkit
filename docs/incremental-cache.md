# Incremental translator cache

The return-slot proof cache is opt-in. Pass `--emit-proof-cache` to
`tools/build.py` when regenerating, or `--emit-proof-cache PATH` directly to
`recomp-translate`. Direct variants, relocation templates, partial function
selections and stack-return reports bypass it. A build with a current
translation stamp can reuse the generated tree without invoking the translator.

## Two independent cache layers

* Pass 1: cache the outcome of each successful plan, including a conservative
  unproven result. Planning errors are retried. The packed proof record
  contains one result per function address and is replaced atomically once
  per module. Both hits and misses contribute to `proven_returns` before
  emission starts.
* Pass 2 (pending): cache successful BodyRow records, keyed by the planning key plus
  emission dependencies, including the complete proven_returns set initially.
  A hit must reconstruct Body (text, address, instruction range, requirements,
  declarations) and EmitReport (fallbacks, slow ops, residency violations,
  promotion failure, return-slot result). Do not cache text alone.
  Preserve account(), ordering and output generation for hits and misses.

`EmitReport` can round-trip through serde alongside `Body`. Its return-slot
decoder maps known wire strings to static reasons and rejects unknown reasons.

## Keys and invalidation

Use a versioned canonical encoding and cryptographic digest. Include the
translator executable digest (not just a Git revision), effective settings,
target/module identity, IR and relevant image/relocation inputs. Planning
depends on BodyContext::plan_options, return-stack policy and call facts;
emission additionally uses BodyContext::emit_context and interior entries.
The environment switches that `main.rs` folds into `Switches`
(`RK_NO_DIRECT`, `RK_NO_DESCRIPTORS`, `RK_NO_ROOTS`, `RK_X87_DYNAMIC`) are
planning inputs and belong in the key, as does relocation mode
(`ctx.reloc`, which `plan_one` passes to `lower_with`). Profiling switches
(`RK_PROFILE_EMIT*`), the allocator and `--jobs` do not change output and
must stay out of it. The initial implementation must conservatively include
all global inputs until a complete dependency audit proves a narrower key
safe. Do not use
Debug formatting, pointer identities, mtimes or incomplete report dumps as
semantic fingerprints. If an input cannot be represented, bypass caching.

The proof cache fingerprints the executable of the translator, the loaded
program and image, resolved settings, native replacements, loaded facts and
planning switches. These are the inputs to lifting and global analysis, which
still run on a warm translation. This first version invalidates the entire
module's proof record when any of those inputs change.

Later, track individual call facts, direct targets/arguments, x87 modes,
return proofs, entry and relocation dependencies, including negative
lookups. A change in global analysis must invalidate all affected functions,
not merely functions whose instruction bytes changed.

## Storage

Use an ignored build-local directory, bounded size and versioned records.
Validate key, schema, address and payload checksum on read. Missing, invalid
or unsupported records are misses. Publish complete records via temporary
files and atomic rename; concurrent writers must not expose partial records.
Avoid retaining all planned functions in memory. Measure file-count and
serialization overhead before choosing sharding or a packed store.

Keep output staging unchanged initially: rk-output::write assumes a fresh
directory and does not remove stale chunks. Preserving unchanged generated
files is a separate build-pipeline change.

## Acceptance

Compare complete generated trees and semantic reports (excluding timings)
against uncached runs. Exercise cold/warm runs, changed function, changed
global facts, settings and executable changes, corrupt/truncated records,
and concurrent or interrupted writes. Run translator cases and the repository
diff harness as appropriate. Record hit/miss counts for each pass, elapsed
time, peak memory and disk usage. Warm emit below 60 seconds is a target,
not a correctness criterion. Global analysis and native compilation are
separate phases.
