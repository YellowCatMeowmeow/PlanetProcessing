#!/usr/bin/env bash
set -euo pipefail

source_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
build_dir="$source_dir/build/macos"
dist_dir="$source_dir/dist/macos"
destination="$dist_dir/PlanetProcessing.app"

qt_root=${Qt6_ROOT:-$(brew --prefix qtbase)}
openmp_root=${OpenMP_ROOT:-$(brew --prefix libomp)}
tiff_root=${TIFF_ROOT:-$(brew --prefix libtiff)}
qt_plugins=$("$qt_root/bin/qmake" -query QT_INSTALL_PLUGINS)

cmake -S "$source_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_PREFIX_PATH=$qt_root;$openmp_root;$tiff_root" \
    "-DOpenMP_ROOT=$openmp_root"
cmake --build "$build_dir" --parallel "${PLANETPROCESSING_BUILD_JOBS:-8}"

mkdir -p "$dist_dir"
stage=$(mktemp -d "$dist_dir/.bundle.XXXXXX")
cleanup() {
    if [[ -e "$stage/previous.app" || -L "$stage/previous.app" ]]; then
        if [[ ! -e "$destination" && ! -L "$destination" ]]; then
            if ! cmake -E rename "$stage/previous.app" "$destination"; then
                printf 'Previous application is at %s\n' "$stage/previous.app" >&2
                return
            fi
        fi
    fi
    rm -rf -- "$stage"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

cmake --install "$build_dir" --prefix "$stage"
app="$stage/PlanetProcessing.app"
contents="$app/Contents"
executables="$contents/MacOS"
licenses="$contents/Resources/licenses"

if [[ -f "$openmp_root/LICENSE.TXT" ]]; then
    install -m 644 "$openmp_root/LICENSE.TXT" "$licenses/LLVM-OpenMP-LICENSE.txt"
fi
if [[ -f "$tiff_root/LICENSE.md" ]]; then
    install -m 644 "$tiff_root/LICENSE.md" "$licenses/libtiff-LICENSE.md"
fi

# Select the required plugins explicitly. Homebrew also exposes plugins from
# optional Qt modules that can pull unrelated frameworks into the app.
deploy_args=(
    -no-plugins
    "-libpath=$qt_root/lib"
    "-libpath=$openmp_root/lib"
    "-libpath=$tiff_root/lib"
    "-executable=$executables/pp_image"
    "-executable=$executables/sms_cli"
    "-executable=$executables/solar_cli"
)
for plugin in platforms/libqcocoa.dylib platforms/libqoffscreen.dylib \
              imageformats/libqgif.dylib imageformats/libqjpeg.dylib imageformats/libqsvg.dylib; do
    installed="$contents/PlugIns/$plugin"
    mkdir -p "${installed%/*}"
    install -m 755 "$qt_plugins/$plugin" "$installed"
    deploy_args+=("-executable=$installed")
done
printf '[Paths]\nPlugins = PlugIns\n' > "$contents/Resources/qt.conf"

"$qt_root/bin/macdeployqt" "$app" "${deploy_args[@]}"

# Check each bundled Mach-O, since a developer's Homebrew installation could
# otherwise satisfy external dependencies and hide an incomplete deployment.
while IFS= read -r -d '' binary; do
    [[ $(/usr/bin/file -b "$binary") == Mach-O* ]] || continue
    load_commands=$(/usr/bin/otool -l "$binary")
    libraries=$(awk '
        $1 == "cmd" { load = $2 ~ /^LC_(LOAD_DYLIB|LOAD_WEAK_DYLIB|REEXPORT_DYLIB|LOAD_UPWARD_DYLIB|LAZY_LOAD_DYLIB)$/ }
        load && $1 == "name" {
            sub(/^[[:space:]]*name[[:space:]]+/, "")
            sub(/[[:space:]]+\(offset [[:digit:]]+\)$/, "")
            print
        }
    ' <<< "$load_commands")
    while IFS= read -r dependency; do
        case "$dependency" in
            ''|/System/Library/*|/usr/lib/*) continue ;;
            @rpath/*) resolved="$contents/Frameworks/${dependency#@rpath/}" ;;
            @loader_path/*) resolved="${binary%/*}/${dependency#@loader_path/}" ;;
            @executable_path/*) resolved="$executables/${dependency#@executable_path/}" ;;
            *) resolved='' ;;
        esac
        if [[ ! -f "$resolved" ]]; then
            printf '%s has an unbundled dependency %s\n' "$binary" "$dependency" >&2
            exit 1
        fi
    done <<< "$libraries"
done < <(find "$executables" "$contents/Frameworks" "$contents/PlugIns" -type f -print0)

/usr/bin/codesign --verify --deep --strict "$app"
env -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM_PLUGIN_PATH -u DYLD_LIBRARY_PATH -u DYLD_FRAMEWORK_PATH \
    -u DYLD_FALLBACK_LIBRARY_PATH -u DYLD_FALLBACK_FRAMEWORK_PATH \
    QT_QPA_PLATFORM=offscreen OMP_NUM_THREADS="${OMP_NUM_THREADS:-3}" \
    "$executables/PlanetProcessing" --smoke

if [[ -e "$destination" || -L "$destination" ]]; then
    cmake -E rename "$destination" "$stage/previous.app"
fi
cmake -E rename "$app" "$destination"
printf 'Ready %s\n' "$destination"
