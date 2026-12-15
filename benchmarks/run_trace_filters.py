#!/usr/bin/env python3
"""Compare the repaired predicate to the prior committed implementation."""
import hashlib
import json
from pathlib import Path
import platform
import statistics
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
revision="46919db03bd2360e1e9881a82ba0af21e9bb6f4f"
result={"baseline_revision":revision,"compiler":subprocess.check_output(["cc","--version"],text=True).splitlines()[0],
        "machine":platform.platform(),"flags":["-std=c11","-O2"],"repetitions":3,"cases":{}}
with tempfile.TemporaryDirectory(prefix="tempo-trace-bench-") as directory:
    temporary=Path(directory)
    for version in ("before","after"):
        source=(subprocess.check_output(["git","show",revision+":src/trace/trace.c"],cwd=root)
                if version=="before" else (root/"src/trace/trace.c").read_bytes())
        path=temporary/(version+".c");path.write_bytes(source)
        binary=temporary/version
        subprocess.run(["cc","-std=c11","-O2","-I"+str(root/"include"),str(root/"benchmarks/bench_trace_filters.c"),
                        str(path),"-o",str(binary)],check=True)
        rows=[]
        for clauses in (1,100,10000):
            samples=[json.loads(subprocess.check_output([binary,str(clauses)],text=True)) for _ in range(3)]
            durations=[s["run_seconds"] for s in samples]
            rows.append({"clauses":clauses,"median_seconds":statistics.median(durations),
                         "range_seconds":[min(durations),max(durations)],"runs":samples})
        result["cases"][version]={"trace_source_sha256":hashlib.sha256(source).hexdigest(),"rows":rows}
print(json.dumps(result,indent=2,sort_keys=True))
