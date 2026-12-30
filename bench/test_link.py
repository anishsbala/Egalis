"""Check final Linux binaries, including archive selection by the linker."""
import pathlib
import subprocess
import sys


def verify(symbols, variant, link_map=""):
    expected = [] if not variant else ["er10_loopback", "er10_wal"]
    if variant == "plus":
        expected.append("er10_probe")
    marks = [s.split()[-1] for s in symbols.splitlines()
             if s and s.split()[-1].startswith("er10_")]
    if sorted(marks) != sorted(expected):
        raise ValueError(f"{variant}: unexpected profile markers {marks}")
    if not variant:
        if "er10::" in symbols:
            raise ValueError("profile code in plain binary")
        return
    for source in ("wal", "loopback"):
        obj = f"er10_{variant}.dir/src/raft/{source}.cpp.o"
        if obj not in link_map or f"({source}.cpp.o)" in link_map:
            raise ValueError(f"wrong object for {source}")
    for signature, expected_count in (("Wal::core()", 1), ("loopback::serve(", 2)):
        count = sum(" T egalis::raft::" + signature in line and "[clone" not in line
                    for line in symbols.splitlines())
        if count != expected_count:
            raise ValueError(f"{signature} has {count} definitions")


def controls():
    sample = ("0 T er10_loopback\n0 T er10_wal\n0 T egalis::raft::Wal::core()\n"
              "0 T egalis::raft::loopback::serve(A)\n0 T egalis::raft::loopback::serve(B)\n")
    objects = "er10_profile.dir/src/raft/wal.cpp.o er10_profile.dir/src/raft/loopback.cpp.o"
    verify(sample, "profile", objects)
    for symbols, mode, mapping in [
        (sample, "", ""),
        ("0 T er10::now()", "", ""),
        (sample, "plus", objects.replace("profile", "plus")),
        (sample + "0 T er10_wal", "profile", objects),
        (sample, "profile", objects + " libegalis_raft.a(wal.cpp.o)"),
        (sample.replace("Wal::core", "other"), "profile", objects),
    ]:
        try:
            verify(symbols, mode, mapping)
        except ValueError:
            continue
        raise AssertionError("invalid linkage accepted")


if __name__ == "__main__":
    controls()
    if sys.argv[1:] != ["--controls"]:
        nm, server, reference, profile, plus = sys.argv[1:]
        for binary, mode in [(server, ""), (reference, ""), (profile, "profile"), (plus, "plus")]:
            listing = subprocess.check_output([nm, "-C", "--defined-only", binary], text=True)
            mapping = pathlib.Path(binary + ".map").read_text() if mode else ""
            verify(listing, mode, mapping)
