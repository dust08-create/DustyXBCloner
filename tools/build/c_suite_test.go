package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"testing"
)

func findHostCC() (string, error) {
	if envCC := os.Getenv("HOST_CC"); envCC != "" {
		return envCC, nil
	}
	if envCC := os.Getenv("CC"); envCC != "" {
		return envCC, nil
	}
	if p, err := exec.LookPath("gcc"); err == nil {
		return p, nil
	}
	return exec.LookPath("clang")
}

func TestHostCUnitSuite(t *testing.T) {
	cc, err := findHostCC()
	if err != nil {
		t.Skip("no host C compiler (HOST_CC/CC/gcc/clang) found on PATH")
	}

	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatalf("resolve repo root: %v", err)
	}

	outBin := filepath.Join(t.TempDir(), "host_test")
	if runtime.GOOS == "windows" {
		outBin += ".exe"
	}

	args := []string{
		"-std=c11",
		"-Wall",
		"-Wextra",
		"-Werror",
		"-DDXB_HOST_TEST=1",
		"-DCLONER_DEV=1",
		"-I" + filepath.Join(repoRoot, "src"),
		filepath.Join(repoRoot, "tests", "host_test.c"),
		filepath.Join(repoRoot, "src", "boot", "oxos_switch.c"),
		filepath.Join(repoRoot, "src", "util", "mem.c"),
		filepath.Join(repoRoot, "src", "util", "dev_log.c"),
		filepath.Join(repoRoot, "src", "storage", "part_table.c"),
		filepath.Join(repoRoot, "src", "dev", "dev_ctl.c"),
		filepath.Join(repoRoot, "src", "format", "oxb_format.c"),
		filepath.Join(repoRoot, "src", "net", "http_server.c"),
		"-o", outBin,
	}

	cmd := exec.Command(cc, args...)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("compile host C tests failed (%v):\n%s", err, string(out))
	}

	run := exec.Command(outBin)
	out, err := run.CombinedOutput()
	if err != nil {
		t.Fatalf("host C tests failed (%v):\n%s", err, string(out))
	}
	t.Logf("%s", string(out))
}

func TestHostOxbSyncSuite(t *testing.T) {
	cc, err := findHostCC()
	if err != nil {
		t.Skip("no host C compiler (HOST_CC/CC/gcc/clang) found on PATH")
	}

	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatalf("resolve repo root: %v", err)
	}

	outBin := filepath.Join(t.TempDir(), "test_oxb_sync")
	if runtime.GOOS == "windows" {
		outBin += ".exe"
	}

	args := []string{
		"-std=c11",
		"-O2",
		"-Wall",
		"-Wextra",
		"-Werror",
		"-I" + filepath.Join(repoRoot, "src"),
		filepath.Join(repoRoot, "tests", "host", "test_oxb_sync.c"),
		filepath.Join(repoRoot, "src", "format", "oxb_sync.c"),
		filepath.Join(repoRoot, "src", "format", "oxb_format.c"),
		filepath.Join(repoRoot, "src", "boot", "oxos_switch.c"),
		filepath.Join(repoRoot, "src", "util", "mem.c"),
		"-o", outBin,
	}

	cmd := exec.Command(cc, args...)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("compile oxb_sync host tests failed (%v):\n%s", err, string(out))
	}

	run := exec.Command(outBin)
	out, err := run.CombinedOutput()
	if err != nil {
		t.Fatalf("oxb_sync host tests failed (%v):\n%s", err, string(out))
	}
	t.Logf("%s", string(out))
}
