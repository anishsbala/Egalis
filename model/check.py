import argparse
import hashlib
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--toolchain", choices=("52a6ba2", "209da27"), default="52a6ba2")
args = parser.parse_args()
if args.toolchain == "52a6ba2":
    jar = root / "build/tla2tools.jar"
    expected = "660e7b331afbf57249801377f8352d12d953c838bf94e1dedd6b4c42bc6766c8"
    output = root / "build/tlc"
else:
    jar = root / "build/tlc-209da27/tla2tools.jar"
    expected = "649f217632db06cd5ae2f6e4fc82a0ea0872e6471f7b6b59fe19a3e02db5abdf"
    output = root / "build/tlc-209da27/logs"
if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
    sys.exit(f"Unexpected TLC binary for {args.toolchain}")
print("Pinned TLC", args.toolchain, expected, flush=True)
source = root / "model"
output.mkdir(parents=True, exist_ok=True)


def check(name, config, guard=None, violation=None, *, module="Egalis", replacement="TRUE"):
    spec = (source / (module + ".tla")).read_text()
    if guard:
        if spec.count(guard) != 1:
            sys.exit("Mutation guard missing or ambiguous")
        spec = spec.replace(guard, replacement)
    with tempfile.TemporaryDirectory(dir=output) as work:
        cwd = pathlib.Path(work)
        (cwd / (module + ".tla")).write_text(spec)
        shutil.copy(source / (config + ".cfg"), cwd / (module + ".cfg"))
        if violation and not guard:
            with (cwd / (module + ".cfg")).open("a") as cfg:
                cfg.write("\nINVARIANT " + violation + "\n")
        log = output / (name + ".log")
        with log.open("w") as stream:
            result = subprocess.run(
                ["java", "-Xmx768m", "-XX:+UseParallelGC", "-cp", str(jar),
                 "tlc2.TLC", "-workers", "2", "-fp", "0", module],
                cwd=cwd, stdout=stream, stderr=subprocess.STDOUT, timeout=300)
        report = log.read_text(errors="replace")
        print(name, result.returncode, flush=True)
        for line in report.splitlines():
            if any(k in line for k in ("Error:", "states generated", "Finished in", "depth of")):
                print(line, flush=True)
        if violation:
            if (result.returncode != 12 or "Invariant " + violation + " is violated" not in report
                    or "State 2:" not in report):
                sys.exit("Missing expected counterexample: " + str(log))
        elif (result.returncode or "Model checking completed. No error has been found." not in report
              or "0 states left on queue" not in report):
            sys.exit("Incomplete check: " + str(log))


check("double-vote", "three", r"newer \/ vote[j] \in {0,i}", "ElectionSafety")
check("indirect", "repair", violation="NoIndirect")
check("stale", "repair", violation="NoRepair")
for case in ("three", "five", "repair"):
    check(case, case)

check("forgot-ack", "sessions", "q > floor /\\ q <=", "NoReplay",
      module="Sessions", replacement="TRUE /\\ q <=")
check("reused-generation", "sessions", "g = epoch + 1", "NoReplay",
      module="Sessions", replacement="g \\in {epoch,epoch+1}")
check("lost-floor", "sessions", "floor' = floor", "NoReplay",
      module="Sessions", replacement="floor' = 0")
check("unbounded-window", "sessions", "q <= floor + Window", "Bounded", module="Sessions")
check("window-gap", "sessions", "(floor+1)..q \\subseteq cache", "NoHoles", module="Sessions")
check("stale-generation", "sessions", "epoch = g", "Current",
      module="Sessions", replacement="epoch >= g")
check("session-witness", "sessions", violation="NoRollover", module="Sessions")
check("sessions", "sessions", module="Sessions")
check("missing-data-sync", "publication", "data' = cursor + 1", "Backed",
      module="Publication", replacement="data' = data")
check("missing-name-sync", "publication",
      "names' = IF cursor % 2 = 0 THEN cursor + 2 ELSE names", "Backed",
      module="Publication", replacement="names' = names")
check("missing-manifest-sync", "publication", "staged' = TRUE", "SyncedManifest",
      module="Publication", replacement="staged' = FALSE")
check("early-effects", "publication", 'phase = "durable"', "DurableRelease",
      module="Publication", replacement='phase = "renamed"')
check("torn-reopen", "publication", "{cursor, visible}", "DurableRelease",
      module="Publication", replacement="{0, cursor, visible}")
check("rotation-witness", "publication", violation="NoRotatedRecovery", module="Publication")
check("publication", "publication", module="Publication")

check("stale-install", "checkpoints", "stage.pos >= commit", "Monotone", module="Checkpoints")
check("mixed-capture", "checkpoints", "stage' = Image(i)", "Aligned", module="Checkpoints",
      replacement="stage' = [Image(i) EXCEPT !.retries = 0]")
check("missing-image", "checkpoints", "files' = files \\cup {stage.pos}", "Recoverable",
      module="Checkpoints", replacement="files' = files")
check("early-reclaim", "checkpoints", 'phase = "durable"', "Recoverable",
      module="Checkpoints", replacement='phase = "renamed"')
check("lost-commit", "checkpoints", "IF chosen.pos > commit THEN chosen.pos ELSE commit",
      "Monotone", module="Checkpoints", replacement="chosen.pos")
check("checkpoint-witness", "checkpoints", violation="NoRestart", module="Checkpoints")
check("checkpoints", "checkpoints", module="Checkpoints")
