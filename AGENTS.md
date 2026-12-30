# Egalis engineering

Work on feat/er-10-performance in isolation. Read docs/v2.md, docs/v2.json,
the current task brief and issue #7. Check branch, status and revision before edits.
One writer per overlapping tree. Keep all legacy regressions. Start with a
failing test or negative control, retain minimized failures, then repair and
obtain independent specification and quality review including changed oracles.
Park dependencies after three unsuccessful material repair cycles.

Run for Debug and Release (change both occurrences of Debug in build paths
and the build type consistently).

    cmake -S . -B build/Debug -DCMAKE_BUILD_TYPE=Debug
    cmake --build build/Debug --parallel 2
    ctest --test-dir build/Debug --output-on-failure --no-tests=error

Also run Linux GCC/Clang Debug with EGALIS_ENABLE_SANITIZERS=OFF and ON
as in .github/workflows/ci.yml. Record revision, exits, counts, limits,
failures, reviews and next action in the ledger. Keep raw logs in build/.
Only authorized external writes are the feature push, one tracking issue
and one draft PR. No merge, history rewrite, deployment or paid resources.
