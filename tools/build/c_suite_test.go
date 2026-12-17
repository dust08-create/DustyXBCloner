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

func runHostCTest(t *testing.T, binName string, extraFlags []string, relSources []string) {
	t.Helper()

	cc, err := findHostCC()
	if err != nil {
		t.Skip("no host C compiler (HOST_CC/CC/gcc/clang) found on PATH")
	}

	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatalf("resolve repo root: %v", err)
	}

	outBin := filepath.Join(t.TempDir(), binName)
	if runtime.GOOS == "windows" {
		outBin += ".exe"
	}

	args := []string{
		"-std=c11",
		"-Wall",
		"-Wextra",
		"-Werror",
	}
	args = append(args, extraFlags...)
	args = append(args, "-I"+filepath.Join(repoRoot, "src"))
	for _, rel := range relSources {
		args = append(args, filepath.Join(repoRoot, filepath.FromSlash(rel)))
	}
	args = append(args, "-o", outBin)

	cmd := exec.Command(cc, args...)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("compile %s failed (%v):\n%s", binName, err, string(out))
	}

	run := exec.Command(outBin)
	out, err := run.CombinedOutput()
	if err != nil {
		t.Fatalf("%s failed (%v):\n%s", binName, err, string(out))
	}
	t.Logf("%s", string(out))
}

func TestHostCUnitSuite(t *testing.T) {
	runHostCTest(t, "host_test",
		[]string{"-DDXB_HOST_TEST=1", "-DCLONER_DEV=1"},
		[]string{
			"tests/host_test.c",
			"src/boot/oxos_switch.c",
			"src/util/mem.c",
			"src/util/dev_log.c",
			"src/storage/part_table.c",
			"src/dev/dev_ctl.c",
			"src/format/oxb_format.c",
			"src/net/http_server.c",
		},
	)
}

func TestHostOxbSyncSuite(t *testing.T) {
	runHostCTest(t, "test_oxb_sync",
		[]string{"-O2"},
		[]string{
			"tests/host/test_oxb_sync.c",
			"src/format/oxb_sync.c",
			"src/format/oxb_format.c",
			"src/boot/oxos_switch.c",
			"src/util/mem.c",
		},
	)
}

func TestHostGDriveDirectSuite(t *testing.T) {
	runHostCTest(t, "test_gdrive_direct",
		[]string{"-O2"},
		[]string{
			"tests/test_gdrive_direct.c",
			"src/net/tls_client.c",
			"src/net/gdrive_client.c",
		},
	)
}
