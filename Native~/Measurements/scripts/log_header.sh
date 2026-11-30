# Sourced by the other scripts: prints the lines every log starts with.
# The commit comes from UNA_COMMIT when the script runs away from the checkout (a phone, a
# build copied to another machine); otherwise from git in UNA_REPO (default: the checkout
# this file is in).
log_header() {
    repo="${UNA_REPO:-$(cd "$(dirname "$0")/../../.." 2>/dev/null && pwd)}"
    if [ -n "${UNA_COMMIT:-}" ]; then
        echo "# commit=$UNA_COMMIT"
    elif git -C "$repo" rev-parse HEAD >/dev/null 2>&1; then
        dirty=$(git -C "$repo" status --porcelain | wc -l | tr -d ' ')
        echo "# commit=$(git -C "$repo" rev-parse HEAD) uncommitted_files=$dirty"
    else
        echo "# commit=unknown"
    fi
    echo "# date=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "# system=$(uname -srm)"
    if [ -r /proc/cpuinfo ]; then
        echo "# cpu=$(grep -m1 'model name' /proc/cpuinfo | sed 's/.*: //')"
    elif command -v sysctl >/dev/null 2>&1; then
        echo "# cpu=$(sysctl -n machdep.cpu.brand_string 2>/dev/null)"
    fi
    if command -v sw_vers >/dev/null 2>&1; then echo "# os=macOS $(sw_vers -productVersion)"; fi
    if command -v getprop >/dev/null 2>&1; then echo "# os=Android $(getprop ro.build.version.release) abi=$(getprop ro.product.cpu.abi)"; fi
    echo "# command=$*"
}
