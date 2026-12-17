package main

import (
	"flag"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
)

var targetSources = []string{
	"src/boot/entry.S",
	"src/boot/host_probe.c",
	"src/boot/oxos_switch.c",
	"src/util/mem.c",
	"src/util/dev_log.c",
	"src/util/libc_shim.c",
	"src/format/oxb_format.c",
	"src/format/oxb_sync.c",
	"src/storage/part_table.c",
	"src/storage/part_reader.c",
	"src/ui/fb_ui.c",
	"src/net/http_server.c",
	"src/net/net_oxos.cpp",
	"src/main.c",
	"third_party/oxos_net/network/card.cpp",
	"third_party/oxos_net/network/ip.cpp",
	"third_party/oxos_net/network/mdns.cpp",
	"third_party/oxos_net/network/tcp.cpp",
}

var devOnlySources = []string{
	"src/dev/dev_ctl.c",
}

func findTool(toolchainBin, name string) (string, error) {
	candidates := []string{name}
	if runtime.GOOS == "windows" && !strings.HasSuffix(name, ".exe") {
		candidates = append([]string{name + ".exe"}, candidates...)
	}
	if toolchainBin != "" {
		for _, c := range candidates {
			p := filepath.Join(toolchainBin, c)
			if st, err := os.Stat(p); err == nil && !st.IsDir() {
				return p, nil
			}
		}
	}
	for _, c := range candidates {
		if p, err := exec.LookPath(c); err == nil {
			return p, nil
		}
	}
	return "", fmt.Errorf("tool %q not found (set TOOLCHAIN_BIN or add to PATH)", name)
}

func runCmd(name string, args ...string) error {
	cmd := exec.Command(name, args...)
	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr
	if err := cmd.Run(); err != nil {
		return fmt.Errorf("%s %s: %w", filepath.Base(name), strings.Join(args, " "), err)
	}
	return nil
}

func main() {
	repoRoot := flag.String("root", ".", "Repository root directory")
	outPath := flag.String("out", "", "Output .xbe path (default: build/DustyXBCloner.xbe or build/DustyXBCloner-dev.xbe with -dev)")
	devMode := flag.Bool("dev", false, "Build dev variant (CLONER_DEV=1) with UDP :7722 remote control/relaunch")
	toolchainBin := flag.String("toolchain", os.Getenv("TOOLCHAIN_BIN"), "Path to i686-elf toolchain bin directory")
	kernelBin := flag.String("kernel", "", "Optional OXOS H7KRNL binary to embed as section")
	flag.Parse()

	if *outPath == "" {
		if *devMode {
			*outPath = "build/DustyXBCloner-dev.xbe"
		} else {
			*outPath = "build/DustyXBCloner.xbe"
		}
	}

	absRoot, err := filepath.Abs(*repoRoot)
	if err != nil {
		fmt.Fprintf(os.Stderr, "error: %v\n", err)
		os.Exit(1)
	}

	gcc, err := findTool(*toolchainBin, "i686-elf-gcc")
	if err != nil {
		fmt.Fprintf(os.Stderr, "error: %v\n", err)
		os.Exit(1)
	}
	ld, err := findTool(*toolchainBin, "i686-elf-ld")
	if err != nil {
		fmt.Fprintf(os.Stderr, "error: %v\n", err)
		os.Exit(1)
	}
	cxx, err := findTool(*toolchainBin, "clang")
	if err != nil {
		fmt.Fprintf(os.Stderr, "error: %v (needed for C++20 OXOS network stack)\n", err)
		os.Exit(1)
	}

	buildDir := filepath.Join(absRoot, "build")
	objSub := "obj"
	elfName := "DustyXBCloner.elf"
	devDefine := "-DCLONER_DEV=0"
	sources := append([]string(nil), targetSources...)
	if *devMode {
		objSub = "obj-dev"
		elfName = "DustyXBCloner-dev.elf"
		devDefine = "-DCLONER_DEV=1"
		sources = append(sources, devOnlySources...)
	}
	objDir := filepath.Join(buildDir, objSub)
	if err := os.MkdirAll(objDir, 0o755); err != nil {
		fmt.Fprintf(os.Stderr, "error: %v\n", err)
		os.Exit(1)
	}

	cflags := []string{
		"-m32",
		"-march=pentium3",
		"-mno-sse",
		"-mno-mmx",
		"-ffreestanding",
		"-fno-pic",
		"-fno-pie",
		"-fno-stack-protector",
		"-fno-builtin",
		"-Os",
		"-Wall",
		"-Wextra",
		"-Werror",
		"-std=c11",
		devDefine,
		"-I" + filepath.Join(absRoot, "src"),
	}

	cxxflags := []string{
		"--target=i686-elf",
		"-m32",
		"-march=pentium3",
		"-mno-sse",
		"-mno-mmx",
		"-ffreestanding",
		"-fno-exceptions",
		"-fno-rtti",
		"-fno-pic",
		"-fno-pie",
		"-fno-stack-protector",
		"-fno-builtin",
		"-Os",
		"-std=c++20",
		devDefine,
		"-I" + filepath.Join(absRoot, "src"),
		"-I" + filepath.Join(absRoot, "third_party", "oxos_net"),
	}

	var objs []string
	for _, rel := range sources {
		src := filepath.Join(absRoot, filepath.FromSlash(rel))
		objName := strings.NewReplacer("/", "_", "\\", "_", ".", "_").Replace(rel) + ".o"
		obj := filepath.Join(objDir, objName)
		var tool string
		var args []string
		switch {
		case strings.HasSuffix(rel, ".S"):
			tool = gcc
			args = []string{"-m32", "-c", src, "-o", obj}
		case strings.HasSuffix(rel, ".cpp"):
			tool = cxx
			args = append(append([]string(nil), cxxflags...), "-c", src, "-o", obj)
		default:
			tool = gcc
			args = append(append([]string(nil), cflags...), "-c", src, "-o", obj)
		}
		if err := runCmd(tool, args...); err != nil {
			fmt.Fprintf(os.Stderr, "compile failed: %v\n", err)
			os.Exit(1)
		}
		objs = append(objs, obj)
	}

	elfPath := filepath.Join(buildDir, elfName)
	ldScript := filepath.Join(absRoot, "src", "boot", "linker.ld")
	ldArgs := append([]string{"-m", "elf_i386", "-T", ldScript, "-nostdlib", "-o", elfPath}, objs...)
	if err := runCmd(ld, ldArgs...); err != nil {
		fmt.Fprintf(os.Stderr, "link failed: %v\n", err)
		os.Exit(1)
	}

	var extra []XBESectionSpec
	if *kernelBin != "" {
		kdata, err := os.ReadFile(*kernelBin)
		if err != nil {
			fmt.Fprintf(os.Stderr, "read kernel: %v\n", err)
			os.Exit(1)
		}
		extra = append(extra, XBESectionSpec{
			Name:        "H7KRNL",
			VirtualAddr: 0x00200000,
			VirtualSize: uint32(len(kdata)),
			Flags:       xbeSecWritable | xbeSecPreload,
			Data:        kdata,
		})
	}

	xbeBytes, err := BuildXBEFromELF(elfPath, extra)
	if err != nil {
		fmt.Fprintf(os.Stderr, "pack xbe failed: %v\n", err)
		os.Exit(1)
	}

	outFile := *outPath
	if !filepath.IsAbs(outFile) {
		outFile = filepath.Join(absRoot, outFile)
	}
	if err := os.MkdirAll(filepath.Dir(outFile), 0o755); err != nil {
		fmt.Fprintf(os.Stderr, "error: %v\n", err)
		os.Exit(1)
	}
	if err := os.WriteFile(outFile, xbeBytes, 0o644); err != nil {
		fmt.Fprintf(os.Stderr, "write xbe failed: %v\n", err)
		os.Exit(1)
	}

	fmt.Printf("Built %s (%d bytes)\n", outFile, len(xbeBytes))
}
