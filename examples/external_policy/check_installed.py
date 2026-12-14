"""Install into a private staging directory, then compile without checkout headers."""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("source", type=Path)
parser.add_argument("build", type=Path)
parser.add_argument("meson")
parser.add_argument("compiler", nargs="+")
args = parser.parse_args()
with tempfile.TemporaryDirectory(prefix="tempo-external-policy-") as directory:
    work = Path(directory)
    sdk = work / "sdk"
    subprocess.run([args.meson, "install", "-C", str(args.build), "--no-rebuild",
                    "--destdir", str(sdk)], check=True, stdout=subprocess.DEVNULL)
    pc, = sdk.rglob("tempo.pc")
    env = os.environ.copy()
    env.update(PKG_CONFIG_LIBDIR=str(pc.parent), PKG_CONFIG_PATH="",
               PKG_CONFIG_SYSROOT_DIR=str(sdk))
    # Do not let an inherited development-library path satisfy the SDK proof.
    env["LD_LIBRARY_PATH"] = str(pc.parent.parent)
    env["DYLD_LIBRARY_PATH"] = str(pc.parent.parent)
    for key in ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"):
        env.pop(key, None)
    flags = shlex.split(subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "tempo"], env=env, text=True))
    # Copy application sources to prove no implicit checkout include dependency.
    shutil.copyfile(args.source / "examples/native_events.c", work / "main.c")
    shutil.copyfile(args.source / "examples/external_policy/policy.c", work / "policy.c")
    binary = work / "example"
    command = [*args.compiler, "-std=c11", "-DTEMPO_EXAMPLE_POLICY", "main.c", "policy.c",
               *flags, "-Wl,-rpath," + str(pc.parent.parent), "-o", str(binary)]
    print(shlex.join(command), flush=True)
    subprocess.run(command, cwd=work, env=env, check=True)
    for options in ([], ["--nested"], ["--nested", "--conservative"]):
        subprocess.run([str(binary), *options], cwd=work, env=env, check=True)
