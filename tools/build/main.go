package main

import (
	"archive/zip"
	"bytes"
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
	"src/ui/qr.c",
	"src/net/http_server.c",
	"src/net/tls_client.c",
	"src/net/gdrive_client.c",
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

const (
	releaseFolderName = "DustyXBCloner"
	releaseZipName    = "DustyXBCloner-release.zip"
	releaseReadmeText = "DustyXBCloner - Drop-In Release Package\r\n" +
		"=======================================\r\n\r\n" +
		"1. Copy the entire DustyXBCloner folder onto your Xbox (e.g. E:\\Apps\\DustyXBCloner\\).\r\n" +
		"2. You may rename the folder freely; keep default.xbe inside it.\r\n" +
		"3. All runtime paths (such as oauth.json and token.json) resolve relative to\r\n" +
		"   the Xbox launch directory D:\\ (the folder containing default.xbe).\r\n" +
		"4. Launch default.xbe from your Xbox dashboard, then open\r\n" +
		"   http://dustyxbcloner.local/ (or http://<xbox-ip>/) in any web browser.\r\n\r\n" +
		"Optional Direct Google Drive OAuth Setup:\r\n" +
		"- Copy oauth.example.json to oauth.json in the same folder as default.xbe and\r\n" +
		"  replace the placeholder values with your Google Cloud OAuth 2.0 TV /\r\n" +
		"  Limited-Input client_id and client_secret.\r\n" +
		"- Never commit or share your oauth.json or token.json.\r\n"
	releaseOAuthExampleJSON = "{\"client_id\":\"YOUR_TV_CLIENT_ID.apps.googleusercontent.com\",\"client_secret\":\"YOUR_TV_CLIENT_SECRET\"}\n"
)

// BuildReleaseZip packages a ready-to-drop DustyXBCloner/ release folder zip
// containing default.xbe, README.txt, and oauth.example.json.
func BuildReleaseZip(xbeBytes []byte) ([]byte, error) {
	if len(xbeBytes) < 4 || string(xbeBytes[:4]) != xbeMagic {
		return nil, fmt.Errorf("package: invalid XBE payload")
	}
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	entries := []struct {
		name string
		data []byte
	}{
		{releaseFolderName + "/default.xbe", xbeBytes},
		{releaseFolderName + "/README.txt", []byte(releaseReadmeText)},
		{releaseFolderName + "/oauth.example.json", []byte(releaseOAuthExampleJSON)},
	}
	for _, e := range entries {
		w, err := zw.Create(e.name)
		if err != nil {
			return nil, fmt.Errorf("package %s: %w", e.name, err)
		}
		if _, err := w.Write(e.data); err != nil {
			return nil, fmt.Errorf("package %s: %w", e.name, err)
		}
	}
	if err := zw.Close(); err != nil {
		return nil, fmt.Errorf("package close: %w", err)
	}
	return buf.Bytes(), nil
}

func main() {
	repoRoot := flag.String("root", ".", "Repository root directory")
	outPath := flag.String("out", "", "Output .xbe path (default: build/DustyXBCloner.xbe or build/DustyXBCloner-dev.xbe with -dev)")
	devMode := flag.Bool("dev", false, "Build dev variant (CLONER_DEV=1) with UDP :7722 remote control/relaunch")
	packageZip := flag.Bool("package", false, "Package release folder into DustyXBCloner-release.zip alongside the output .xbe")
	toolchainBin := flag.String("toolchain", os.Getenv("TOOLCHAIN_BIN"), "Path to i686-elf toolchain bin directory")
	kernelBin := flag.String("kernel", "", "Optional OXOS H7KRNL binary to embed as section")
	flag.Parse()

	if *packageZip && *devMode {
		fmt.Fprintf(os.Stderr, "error: -package cannot be combined with -dev (release package requires release .xbe)\n")
		os.Exit(1)
	}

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

	if *packageZip {
		zipBytes, err := BuildReleaseZip(xbeBytes)
		if err != nil {
			fmt.Fprintf(os.Stderr, "package failed: %v\n", err)
			os.Exit(1)
		}
		zipPath := filepath.Join(filepath.Dir(outFile), releaseZipName)
		if err := os.WriteFile(zipPath, zipBytes, 0o644); err != nil {
			fmt.Fprintf(os.Stderr, "write zip failed: %v\n", err)
			os.Exit(1)
		}
		fmt.Printf("Packaged %s (%d bytes)\n", zipPath, len(zipBytes))
	}
}
