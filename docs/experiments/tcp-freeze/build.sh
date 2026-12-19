#!/usr/bin/env bash
# Run from the project root on each server, serially, at an explicit clean commit.
set -euo pipefail
export LC_ALL=C
base=${CPNETFLUX_RX_ARTIFACTS:?set the absolute artifacts path}
version=${1:?specify the full commit}
test "$version" = "$(git rev-parse HEAD)"
git diff --quiet HEAD
test "${base:0:1}" = /
v=${version:0:9}
dest=$base/$v
evidence=${base%/*}/freeze/$v
mkdir -p "$evidence"
test ! -e "$dest" && test ! -e "$dest.id" || exit 2
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON > "$evidence/config.log" 2>&1
cmake --build build -j 12 > "$evidence/build.log" 2>&1
grep -E '^(CMAKE_(CXX_COMPILER:|CXX_FLAGS[A-Z_]*:|GENERATOR:|BUILD_TYPE:)|CPNETFLUX_)' build/CMakeCache.txt | sort > "$evidence/flags"
grep -qx 'CMAKE_BUILD_TYPE:STRING=RelWithDebInfo' "$evidence/flags"
test "$(sha256sum "$evidence/flags" | cut -d' ' -f1)" = 098076dbae60d3d4d5f71566f1cc7eafbfdb16b95aa59c4607d0626bdedab93e
python3 -B - "$version" <<'PY'
import json,sys
assert json.load(open('build/build-info.json'))['source_revision']==sys.argv[1]
PY
ctest --test-dir build -j 1 --no-tests=error -R 'cpnetflux_v3_memory_smoke|PersistentSessionTest|PersistentDirectoryBatchTest|ManifestSerializationWorkTest|DownloadManifestEncodingCacheTest|DownloadManifestTest|WorkExecutorTest|DynamicFileQueueTest|RangePlanner|FramedDataSocketTest|TmpfsPagePipeline|ReceiveLocality|MappedFileWindow|MappedCollapse|automatic_download|ReceiveHandoff|TmpfsReceive|PersistentTreeRangeTest|TransferSessionTest|DownloadSessionTest|[Cc]heckpoint|[Rr]esume|PersistentDataSessionTest|TreeTransferOptionsTest|mapped_download_config|mapped_download_fault|gridftp_data_tls_smoke|tree_download_smoke|tree_upload_smoke|large_data_smoke|gridftp_control_tls_smoke|tree_receiver_policy_smoke|tree_control_reuse_smoke|tree_pipeline_sidecar_smoke|tree_scheduler_smoke' --output-on-failure > "$evidence/ctest.log" || { tail -n 55 "$evidence/ctest.log"; exit 1; }
grep '100% tests passed' "$evidence/ctest.log"
if grep -Eq 'Skipped|Not Run' "$evidence/ctest.log"; then exit 3; fi
test "$(git rev-parse HEAD)" = "$version"
git diff --quiet HEAD
mkdir "$dest"
mkdir -p "$dest/bin" "$dest/share/cpnetflux"
cp build/{cpnetflux,cpnetflux-gridftp-server,cpnetflux-tree-download-client} "$dest/bin/"
cp build/build-info.json "$dest/share/cpnetflux/"
(
    echo "$version"
    echo "$(sha256sum "$evidence/flags" | cut -d' ' -f1) CMAKE_CONFIG_SHA256"
    cat "$evidence/flags"
    cd "$dest"
    sha256sum bin/{cpnetflux,cpnetflux-gridftp-server,cpnetflux-tree-download-client} share/cpnetflux/build-info.json
) > "$dest.id"
sha256sum build/{cpnetflux,cpnetflux-gridftp-server,cpnetflux-tree-download-client,cpnetflux-v3-memory-bench,build-info.json} > "$evidence/binaries"
sha256sum "$dest.id" "$evidence/binaries"
