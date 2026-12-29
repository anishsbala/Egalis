# Execution record

[Issue #5](https://github.com/anishsbala/Egalis/issues/5) tracks this branch.
See [machine ledger](er.json) and [ADR 0002](adr/0002-raft.md).
Use git log with the task ID for the containing commit and record the reviewed
head in the next checkpoint to avoid a self-referential hash.

## ER-00 brief

Pin clean main, inventory source and tests, measure baseline, preserve legacy
work and establish the dependency gates without changing production code.
Control for scope creep with git diff --exit-code 32e0c85 -- CMakeLists.txt
include src tests .github. Require independent audit before advancing.

Remote and local main agreed. No tracking issue existed. PRs #1–4 cover
workflow, fast agreement and slow agreement. Dirty orchestration and milestone
12 worktrees were left untouched. Main had no AGENTS or workflow state.
Use the issue and this ledger for ER work. Native read-only protocol and
verification specialists supplied guard, migration and oracle designs.
Superpowers worktree and verification practices apply. No repo-upgrade skill
was located, so use the explicit audit, regression and independent review gates.

Windows uses CMake 3.31.6, Ninja, UCRT GCC 14.2 and an existing GoogleTest
prefix. Run AGENTS commands with -G Ninja, -DCMAKE_COMPILE_WARNING_AS_ERROR=ON,
-DCMAKE_CXX_COMPILER=g++.exe, -DCMAKE_MAKE_PROGRAM pointing to Ninja,
-DCMAKE_PREFIX_PATH pointing to the dependency prefix and sanitizers OFF.
Linux sanitizer runs use CI because Windows CMake rejects that option.
GitHub declined a retry of 38812760706 due to age. Pushing the same commit
to the isolated branch triggered [baseline CI](https://github.com/anishsbala/Egalis/actions/runs/52606787634).
All six configurations passed 122/122. Local configure, build and test each exited 0 in Debug and Release. JUnit files are build/Debug/Debug.xml and build/Release/Release.xml. All four CI jobs succeeded with counts checked in their logs.

Immediately after git worktree add, git status -sb returned only
`## feat/egalis-raft` at 32e0c855d96af7154872d9e27352d2c7d3219005.
The independent audit confirmed counts and scope and requested explicit
command bindings and the initial clean status. The local invocation follows.

```powershell
$toolsRoot='C:/Coding Projects/Egalis/build/tooling'
$env:Path="C:/msys64/ucrt64/bin;$toolsRoot/cmake/data/bin;$env:Path"
$prefix='C:/Coding Projects/Egalis/build/history-preparation/a08bcd44afc749c398271347550bcace/dependency-prefix'

cmake --version
g++ --version
Test-Path $prefix
foreach($config in 'Debug','Release'){
    cmake -S . -B build/$config -G Ninja "-DCMAKE_BUILD_TYPE=$config" -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe "-DCMAKE_MAKE_PROGRAM=$toolsRoot/bin/ninja.exe" "-DCMAKE_PREFIX_PATH=$prefix" -DEGALIS_ENABLE_SANITIZERS=OFF
    if($LASTEXITCODE){exit $LASTEXITCODE}
    cmake --build build/$config --parallel 2 > build/$config-build.log
    if($LASTEXITCODE){Get-Content build/$config-build.log -Tail 15;exit 1}
    ctest --test-dir build/$config --output-on-failure --no-tests=error --output-junit "$config.xml" | Select-Object -Last 6
    if($LASTEXITCODE){exit $LASTEXITCODE}
}
```

## ER-01 brief

ER-00 passed review after one documentation fix at 316cabe.
[Draft PR](https://github.com/anishsbala/Egalis/pull/6) remains open.
Model fixed voters, term changes, votes, append, commit, apply and delayed
traffic. Check historical election safety, log matching, leader completeness,
commit monotonicity and application safety. Require a double-vote counterexample
in an isolated copy, clean exhaustive runs, reachability witnesses and fresh
independent review of both contract and oracle. No C++ changes at this gate.

[Model report](../model/README.md) records clean runs and the minimized
double-vote trace. Early TLC harness errors (exit 150, tuple token spacing
then module path) were corrected before measurement. The final runner
exited 0. Both local suites passed 122/122 again. Independent model review
passed with two notes. The stale witness only demonstrates a queued message,
so require a concrete suffix repair test in ER-02. Probe counts and times
are retained in er.json. Await exact revision Linux CI.

ER-01 passed both [PR](https://github.com/anishsbala/Egalis/actions/runs/52608324420)
and [push](https://github.com/anishsbala/Egalis/actions/runs/52608316034)
checks at 6886cf5, including TLC. CI warned about the Node 20 action runtime.

## ER-02 brief

Base 6886cf578b8cc9a24b3d558b61b06a96bdc0a5fe. Implement the Figure 2
contract in model/README.md with a separate egalis_raft target, preserving
the three legacy test executables. Use the same deterministic transitions
for simulated and later live traffic. Define group-scoped typed envelopes,
canonical 3/5 voters, checked increments, timer generations and injected
election jitter. Exclude self traffic. Fence higher terms before checking
response correlation. Preserve match and reject stale failure probes.
Test actual suffix repair and a delayed heartbeat at a shorter prefix.
Use a persistence boundary with no dependent effects released until success.
Serialized synchronous completion is allowed to simplify ordering and
eliminate forgotten asynchronous writes. No disk durability claim.

Start red. Require direct deterministic 3/5 voter regressions including
minority isolation and healed stabilization, prior-term majority followed
by indirect commit, committed prefix protection, term changes, split votes,
delayed responses, invalid identities and persistence errors. Record the
handler/test mapping and run legacy and new Debug/Release suites, fresh
independent review and exact-revision sanitizer CI before ER-03.

[Core mapping](raft-core.md) records the synchronous persistence choice.
Waiting for an outstanding range across heartbeats avoids starving slow peers.
The inert step failed seven tests. Replacing pending probes unconditionally
failed RoundTripLongerThanHeartbeat. Restoring the guard passed all ten
targeted tests. Both local suites passed 132/132. Independent core review
requested a delayed grant, prefix and apply observers, timer refresh check
and current mapping. Recheck passed after those changes. The same ER-00
commands passed 133/133 in both configurations. No disk or KV success claim.
