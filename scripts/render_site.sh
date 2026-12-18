#!/bin/bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo 'Usage: render_site.sh OUTPUT_DIRECTORY' >&2
    echo 'Optional: GH_TOKEN for API limits.' >&2
    exit 1
fi

output_dir="$1"
project_root="$(cd "$(dirname "$0")/.." && pwd)"
repo='zidell/givoice'

auth=()
if [[ -n "${GH_TOKEN:-}" ]]; then auth=(-H "Authorization: Bearer $GH_TOKEN"); fi

# Each platform ships from its own tag series (macos-v*, linux-v*, windows-v*) with fixed
# asset names, so the page links straight to the files of the newest release of each.
# Read published releases rather than tags: a tag exists while its release is still building.
releases="$(curl -fsSL ${auth[@]+"${auth[@]}"} "https://api.github.com/repos/$repo/releases?per_page=100")"
latest_version() {
    jq -r --arg prefix "$1-v" '.[] | select(.draft | not) | .tag_name |
        select(startswith($prefix)) | ltrimstr($prefix)' <<< "$releases" |
        { grep -E '^[0-9]+\.[0-9]+\.[0-9]+$' || true; } | sort -V | tail -n 1
}
macos_version="$(latest_version macos)"
linux_version="$(latest_version linux)"
windows_version="$(latest_version windows)"
for platform in macos linux; do
    version_var="${platform}_version"
    if [[ -z "${!version_var}" ]]; then
        echo "$platform 릴리스 버전을 찾지 못했습니다" >&2
        exit 1
    fi
done

macos_release="$(curl -fsSL ${auth[@]+"${auth[@]}"} "https://api.github.com/repos/$repo/releases/tags/macos-v$macos_version")"
asset_size() {
    jq -r --arg name "$1" '.assets[] | select(.name == $name) | .size' <<< "$macos_release" |
        awk '{ printf "%.1f MB", $1 / 1000000 }'
}
macos_arm64_size="$(asset_size Givoice-macos-arm64.dmg)"
macos_x64_size="$(asset_size Givoice-macos-x64.dmg)"
macos_arm64_label="${macos_arm64_size:+$macos_arm64_size · }DMG"
macos_x64_label="${macos_x64_size:+$macos_x64_size · }DMG"

mkdir -p "$output_dir"
sed -e "s/__MACOS_VERSION__/$macos_version/g" \
    -e "s/__LINUX_VERSION__/$linux_version/g" \
    -e "s/__WINDOWS_VERSION__/$windows_version/g" \
    -e "s/__MACOS_ARM64_SIZE__/$macos_arm64_label/g" \
    -e "s/__MACOS_X64_SIZE__/$macos_x64_label/g" \
    "$project_root/site/index.html" > "$output_dir/index.html"
# Until the first windows-v* release exists, leave the Windows download out.
if [[ -z "$windows_version" ]]; then
    sed -i.bak -e '/data-windows/d' "$output_dir/index.html"
    rm -f "$output_dir/index.html.bak"
fi

# Keep linux-version.txt for older clients. New clients use the size and
# SHA-256 calculated by GitHub for the exact asset in the published release.
update_feed() {
    local platform="$1" version="$2" asset="$3" metadata
    [[ -n "$version" ]] || return 0
    metadata="$(jq -r --arg tag "$platform-v$version" --arg name "$asset" '
        .[] | select(.tag_name == $tag and (.draft | not)) | .assets[] |
        select(.name == $name and .state == "uploaded") |
        select((.digest // "") | test("^sha256:[0-9a-f]{64}$")) |
        "\(.size) \(.digest | ltrimstr("sha256:"))"' <<< "$releases")"
    if [[ -n "$metadata" ]]; then
        printf '%s %s\n' "$version" "$metadata" > "$output_dir/$platform-update.txt"
    fi
}
update_feed linux "$linux_version" Givoice-ubuntu-amd64
update_feed windows "$windows_version" Givoice-windows-x64.exe

for arch in arm64 x64; do
    if ! curl -fsL -o "$output_dir/appcast-$arch.xml" \
        "https://github.com/$repo/releases/download/macos-v$macos_version/appcast-$arch.xml"; then
        rm -f "$output_dir/appcast-$arch.xml"
        echo "macos-v$macos_version 릴리스에 appcast-$arch.xml이 없어 업데이트 피드를 건너뜁니다." >&2
    fi
done
printf '%s\n' "$linux_version" > "$output_dir/linux-version.txt"

cp "$project_root/assets/givoice.svg" "$output_dir/logo.svg"
mkdir -p "$output_dir/screenshots"
cp "$project_root/assets/screenshots/givoice-flow.gif" "$output_dir/screenshots/givoice-flow.gif"
cp "$project_root/assets/screenshots/givoice-windows-flow.gif" "$output_dir/screenshots/givoice-windows-flow.gif"
cp "$project_root/assets/screenshots/macos-menu-preview.png" "$output_dir/screenshots/macos-menu-preview.png"
cp "$project_root/assets/screenshots/windows-menu-preview.png" "$output_dir/screenshots/windows-menu-preview.png"
cp "$project_root/site/robots.txt" "$output_dir/robots.txt"
cp "$project_root/site/sitemap.xml" "$output_dir/sitemap.xml"
touch "$output_dir/.nojekyll"
