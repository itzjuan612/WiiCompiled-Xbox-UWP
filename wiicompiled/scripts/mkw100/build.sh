#!/bin/sh
# mkw100 build on macOS arm64: the fork's translator (it knows translation.player_slot_sites, the
# bundled v0.9.3 one does not), translation, manifests, build shards, then the runtime.
#
#   scripts/mkw100/build.sh [build-dir] [jobs]     default build-macos (made when missing), all cores
#
# Aurora is built from aurora-mkw100/, a private copy of the aurora-main submodule with
# patches/aurora/*.patch applied, like Build-MKW100.ps1 does. Without the patches the frame buffers
# are too small for big races.
#
# Needs Homebrew `dotnet` (compiles the net8.0 translator; dotnet@8's 8.0.1xx compiler is too old
# for the Tomlyn source generator) and `dotnet@8` (runs it), plus ninja (Homebrew's, or the WiiCompiled
# Setup app's when there is none on the PATH).
# Measured on an M5 Pro: 73 s when translation changes many functions, 18 s when nothing changed.
set -eu

cd "$(dirname "$0")/../.."
BUILD_DIR=${1:-build-macos}
SDK=/opt/homebrew/opt/dotnet/bin/dotnet
RUNTIME_ROOT=/opt/homebrew/opt/dotnet@8/libexec
PROJECT=projects/mkwii/recomp.yml
JOBS=${2:-$(sysctl -n hw.ncpu)}
AURORA=aurora-mkw100
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1

stage() { printf '[build %s/7] %s (%s)\n' "$1" "$2" "$(date +%H:%M:%S)"; }
translator() { DOTNET_ROOT=$RUNTIME_ROOT build-translator/Translator.Cli "$@"; }

stage 1 "translator"
"$SDK" build translator/src/Translator.Cli/Translator.Cli.csproj -c Release -o build-translator -v quiet -nologo

stage 2 "translate"
mkdir -p generated/functions generated/build_shards build/base
translator translate-recursive 0x800060A4 --project "$PROJECT" --outdir generated/functions \
    --output-metadata generated/base_translation_output.json \
    --production-source-bundle generated/base_translation_sources.bin \
    --no-function-files --prune-stale --threads "$JOBS"

stage 3 "base manifest"
translator emit-base-manifest --project "$PROJECT" --out build/base --functions-dir generated/functions \
    --translation-output-metadata generated/base_translation_output.json --region P

stage 4 "data init"
translator generate-data-init --project "$PROJECT"

stage 5 "build shards"
translator emit-build-shards --project "$PROJECT" --base-metadata generated/base_translation_output.json \
    --base-functions-dir generated/functions --native-source-dir runtime/src --out generated/build_shards

stage 6 "patched aurora"
[ -f aurora-main/CMakeLists.txt ] || { echo "aurora-main is empty: git submodule update --init --recursive" >&2; exit 1; }
# Copied again only when the submodule's commit, a local change or new file in it, or a patch differs.
want=$({ git -C aurora-main rev-parse HEAD; git -C aurora-main diff HEAD
         (cd aurora-main && git ls-files -oz --exclude-standard | xargs -0 shasum -a 256)
         cat patches/aurora/*.patch; } | shasum -a 256)
if [ "$(cat "$AURORA/.mkw100-patch-stamp" 2>/dev/null)" != "$want" ]; then
    # By content and without the old file times: a file a patch no longer touches must look new to ninja.
    rsync -rlpc --delete --exclude .git aurora-main/ "$AURORA/"
    for patch in patches/aurora/*.patch; do
        git apply --whitespace=nowarn --directory="$AURORA" "$patch"
    done
    printf '%s\n' "$want" > "$AURORA/.mkw100-patch-stamp"
fi

stage 7 "runtime ($BUILD_DIR)"
if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
    NINJA=$(command -v ninja || echo "/Applications/WiiCompiled Setup.app/Contents/Resources/tools/arm64/ninja")
    [ -x "$NINJA" ] || { echo "ninja not found: brew install ninja" >&2; exit 1; }
    cmake -S runtime -B "$BUILD_DIR" -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DAURORA_SDL3_PROVIDER=vendor \
        -DMKW_AURORA_DIR="$PWD/$AURORA"
else
    # Also moves a build directory made before this script patched aurora over to the patched copy.
    cmake -DMKW_AURORA_DIR="$PWD/$AURORA" "$BUILD_DIR"
fi
cmake --build "$BUILD_DIR" --target WiiCompiled --parallel "$JOBS"
