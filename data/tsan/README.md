# ThreadSanitizer logs

These two logs were produced by `scripts/run_tsan.sh` in a Linux container (Ubuntu 24.04, g++ 13.3, 4 vCPUs)
by the AI assistant while checking the code, because MinGW on Windows has no ThreadSanitizer.
- `stress_tsan.log`: all real variants under TSan, 0 race reports.
- `buggy_tsan.log`: the deliberately broken `BuggyCountHT`, race on its shared counter reported (expected).
If you re-run `bash scripts/run_tsan.sh` yourself (e.g. in WSL), these files are overwritten with your results.
