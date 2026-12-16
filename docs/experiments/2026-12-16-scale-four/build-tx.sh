#!/usr/bin/env bash
# R770-1. Use the pinned checkout in $D/tx-source and verified Go 1.26.12 under $D/go.
# git clone https://github.com/jolynch/tx.git "$D/tx-source"
# git -C "$D/tx-source" checkout --detach 6dfb3fcee085213e294a65c8ea89e644b7dc96f7
D=/home/Su/experiments/CPNetFlux/2026-12-16-scale-four
export PATH="$D/go/bin:$PATH" GOPATH="$D/gopath" GOCACHE="$D/gocache" GOTOOLCHAIN=local
set -eu
cd "$D/tx-source"
test "$(git rev-parse HEAD)" = 6dfb3fcee085213e294a65c8ea89e644b7dc96f7
git diff --quiet HEAD
python3 - <<'PY'
from pathlib import Path
import json
src=Path.cwd()/'client_tcp.go'
target=src.parent.parent/'bind.go'
line='d := net.Dialer{Timeout: 5 * time.Second, KeepAlive: 30 * time.Second}'
code=src.read_text()
assert code.count(line)==1
target.write_text(code.replace(line,line+'''
        local := net.ParseIP(os.Getenv("CPNETFLUX_TX_BIND"))
        if local == nil { return nil, errors.New("missing local bind IP") }
        d.LocalAddr = &net.TCPAddr{IP: local}'''))
(target.parent/'overlay.json').write_text(json.dumps({'Replace':{str(src):str(target)}}))
PY
go version
go mod download
go mod verify
go build -trimpath -overlay="$D/overlay.json" -o "$D/tx-bind" ./cmd/tx
sha256sum "$D/tx-bind"
scp -q "$D/tx-bind" r770-2:"$D/"
ssh -n r770-2 "sha256sum $D/tx-bind" | cmp - <(sha256sum "$D/tx-bind")
