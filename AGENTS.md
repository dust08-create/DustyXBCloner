# AGENTS.md — `DustyXBCloner` Project Rules

## 1. Public Repository Hygiene (Strict)
- **Public repo:** `dust08-create/DustyXBCloner` is public.
- **NEVER** commit secrets, OAuth client secrets, personal tokens, Xbox EEPROM dumps, HDD keys, serial numbers, or stock Microsoft/game binary bytes.
- **NEVER** hardcode local Windows/user paths (e.g. `C:\Users\...` or OneDrive paths) in source code, scripts, build configs, or docs. Use environment variables (`TOOLCHAIN_BIN`, `PATH`) and relative paths only.

## 2. Target Hardware & Compiler Constraints
- **CPU:** Original Xbox Pentium III (733 MHz Coppermine, 32-bit x86).
- **Compiler flags:** Always compile target C code with `-m32 -march=pentium3 -mno-sse -mno-mmx -ffreestanding -fno-pic -fno-pie -fno-stack-protector` (no SSE/MMX in kernel/boot/interrupt-sensitive paths unless explicitly guarded).
- **Memory budget:** Strictly respect the **64 MB stock Xbox RAM** ceiling (~26.4 MB active budget per `docs/DESIGN.md`). Prefer static pools and fixed buffers over dynamic heap allocation.
- **Safety:** EEPROM is strictly read-only in backup/restore flows. Destructive restore endpoints (`PUT /api/v1/restore/*`) must remain locked (`403 Forbidden`) until physically unlocked on the console.

## 3. Build & Test Requirements
- All Go and host C unit tests must pass before committing:
  - `go test ./...` inside `tools/build/` (includes XBE packer tests and host-compiled C unit tests for HTTP routing, `oxb-v1` structs, and `OXOS_HANDOFF_BLOCK` / EEPROM serialization).
- Target `.xbe` build must compile cleanly with `i686-elf-gcc` + `i686-elf-ld` via `tools/build`.
- Never push directly to `main`; always work on a feature branch (`task/<issue>-<slug>`) and open a PR.
