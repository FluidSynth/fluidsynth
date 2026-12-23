#!/usr/bin/env bash
# Execute Android/Bionic binaries directly on the ARM host's Linux kernel.
# GitHub's hosted ARM runners do not expose nested KVM for an accelerated Android
# guest. Reuse their kernel to test both ARM ABIs without CPU emulation; this path
# does not exercise Android framework services or Android device drivers.
set -euo pipefail
abi=${1:?Usage: android-run-native-tests.sh <ABI> <test-bundle> <work-directory>}
bundle=$(realpath "${2:?Specify a test bundle}")
work=${3:?Specify a work directory}
test "$(uname -m)" = aarch64
case "$abi" in
    armeabi-v7a|arm64-v8a) ;;
    *) echo "Unsupported native Android ABI: $abi" >&2; exit 1 ;;
esac
if grep -l 'qemu-\(arm\|aarch64\)' /proc/sys/fs/binfmt_misc/* 2>/dev/null; then
    echo 'Disable QEMU binfmt handlers before checking native ARM execution.' >&2
    exit 1
fi
mkdir -p "$work"
work=$(realpath "$work")
tar -xzf "$bundle" -C "$work"
runtime="$work/runtime"
root="$work/root"
# Android reserves UID/GID 2000 for shell. Mount and ownership setup use sudo;
# execute tests as this unprivileged Android identity.
android_shell=2000:2000
mkdir -p "$root"/{system,proc,dev,data/local/tmp/fluidsynth-tests} "$work/logs"
cleanup() {
    local status=$?
    trap - EXIT
    for directory in dev proc system; do
        if mountpoint -q "$root/$directory"; then
            sudo umount "$root/$directory" || sudo umount -l "$root/$directory" || true
        fi
    done
    exit "$status"
}
trap cleanup EXIT
# Print the host capabilities before running anything: GitHub's ARM fleet mixes
# Neoverse-N2 (AArch32 capable) and Neoverse-V3 (64-bit only) instances, and the
# CPU op-mode line is what explains an armeabi-v7a skip.
uname -a
lscpu
# Bind the Bionic userspace read-only; /proc and /dev expose host kernel views.
sudo mount --bind "$runtime/system" "$root/system"
sudo mount -o remount,bind,ro "$root/system"
sudo mount -t proc proc "$root/proc"
sudo mount --bind /dev "$root/dev"
print_runtime_diagnostics() {
    local shell
    shell=$(readlink -f "$root/system/bin/sh" 2>/dev/null || true)
    printf 'Resolved runtime shell: %s\n' "${shell:-<unresolved>}"
    ls -l "$root/system/bin/sh" "$root/system/bin/linker" "$root/system/bin/linker64" 2>&1 || true
    if [[ -n "$shell" ]]; then
        readelf -h "$shell" 2>&1 || true
    fi
}

# The Bionic shell of an armeabi-v7a runtime is a 32-bit ARM ELF. Inspect it on disk,
# because the file stays valid even when the host kernel cannot execute AArch32.
runtime_is_aarch32() {
    local shell header
    shell=$(readlink -f "$root/system/bin/sh" 2>/dev/null) || return 1
    [[ -f "$shell" && -f "$root/system/bin/linker" ]] || return 1
    header=$(readelf -h "$shell" 2>/dev/null) || return 1
    grep -qE 'Class:[[:space:]]*ELF32' <<<"$header" || return 1
    grep -qE 'Machine:[[:space:]]*ARM[[:space:]]*$' <<<"$header" || return 1
}

# A kernel without AArch32 EL0 reports only 64-bit CPU op-modes.
host_lacks_aarch32() {
    local op_modes
    op_modes=$(lscpu | sed -n 's/^CPU op-mode(s):[[:space:]]*//p')
    [[ "$op_modes" != *32-bit* ]]
}

# AArch32 EL0 is optional on ARMv8+ cores. Kernels without it reject 32-bit ELFs with
# ENOEXEC, which coreutils chroot then retries through /bin/sh (absent in a Bionic
# root), so the probe surfaces ENOENT instead of "Exec format error".
if ! probe=$(sudo chroot --userspec="$android_shell" "$root" /system/bin/sh -c 'exit 0' 2>&1); then
    printf 'Android runtime probe output: %s\n' "$probe" >&2
    print_runtime_diagnostics >&2
    # Skip only when the 32-bit runtime itself is intact and the host objectively
    # lacks AArch32. Any other probe failure stays fatal so real breakage is not hidden.
    if [[ "$abi" == armeabi-v7a ]] && runtime_is_aarch32 && host_lacks_aarch32; then
        # Native AArch32 execution is being retired from the hosted ARM fleet, and the
        # build of armeabi-v7a artifacts is unaffected. Skip rather than fail the job.
        op_modes=$(lscpu | sed -n 's/^CPU op-mode(s):[[:space:]]*//p')
        warning="This runner cannot execute 32-bit ARM (AArch32) code natively, so the armeabi-v7a tests were skipped. Host CPU op-modes: ${op_modes:-unknown}"
        echo "::warning::$warning"
        if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
            printf '## armeabi-v7a tests skipped\n\n%s\n' "$warning" >> "$GITHUB_STEP_SUMMARY"
        fi
        printf 'SKIP: %s\n' "$warning" >&2
        exit 0
    fi
    printf '::error::Android runtime probe failed: %s\n' "$probe" >&2
    exit 1
fi
cp -a "$work/tests/." "$root/data/local/tmp/fluidsynth-tests/"
sudo chown -R "$android_shell" "$root/data"
cat "$runtime/provenance.txt"
grep -E '^ro\.(build.version.sdk|product.cpu.abi)=' "$runtime/system/build.prop"
sdk_api=$(sed -n 's/^ro\.build\.version\.sdk=//p' "$runtime/system/build.prop")
printf 'Execution: native %s CPU, Android API %s Bionic, host Linux kernel\n' "$abi" "${sdk_api:-unknown}"
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ANDROID_TEST_CHROOT="$root" timeout 600 \
    bash "$script_dir/../../test/run-android-tests.sh" "$work/tests" 2>&1 \
    | tee "$work/logs/native-tests.log"
